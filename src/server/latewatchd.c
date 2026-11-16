/* SPDX-License-Identifier: MIT */
/*
 * latewatchd: deadline, alive and sequence supervisor for QNX 8.0.
 *
 * One SCHED_FIFO thread owns the supervision core and serves a channel
 * published with name_attach(). Tasks register with MsgSend and report with
 * pulses. A periodic timer pulse on the same channel detects silent tasks.
 * Violations drive an escalation ladder: log, degrade (SIGUSR1 to the task),
 * restart (kill and respawn tasks this daemon launched), and finally
 * withholding the watchdog kick.
 *
 * Usage: latewatchd [-p prio] [-t tick_us] [-s name=/path/to/program]...
 */
#include <errno.h>
#include <pthread.h>
#include <secpol/secpol.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "latewatch/blackbox.h"
#include "server.h"

extern char **environ;

#define BLACKBOX_COOLDOWN_NS 2000000000ull   /* one incident per 2 s at most */
#define BLACKBOX_TIMEOUT_NS  20000000ull     /* never wait > 20 ms on the recorder */

static int g_bb_coid = -1;
static lw_ns_t g_bb_last;

lw_server_t g_srv = { .lock = PTHREAD_MUTEX_INITIALIZER, .secpol_type = "-" };

/* Custom security-policy permission "latewatch:register". With a policy loaded,
 * only types granted it may register. Without a policy, libsecpol allows
 * root callers only. */
static secpol_permission_t *g_register_perm;

static volatile sig_atomic_t g_stop;

static void on_stop(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* On SIGTERM/SIGINT, stop every task we launched so none is orphaned. */
static void shutdown_launched(void)
{
    pthread_mutex_lock(&g_srv.lock);
    for (unsigned i = 0; i < g_srv.n_launch; i++) {
        if (g_srv.launch[i].pid > 0) {
            kill(g_srv.launch[i].pid, SIGKILL);
            printf("latewatchd: shutdown: stopped %s pid %d\n", g_srv.launch[i].name,
                   (int)g_srv.launch[i].pid);
        }
    }
    pthread_mutex_unlock(&g_srv.lock);
}

typedef union {
    uint16_t type;
    struct _pulse pulse;
    lw_msg_register_t reg;
} lw_rx_t;

lw_ns_t lw_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (lw_ns_t)ts.tv_sec * 1000000000u + (lw_ns_t)ts.tv_nsec;
}

const char *lw_kind_name(lw_kind_t k)
{
    switch (k) {
    case LW_ALIVE_MISSED: return "alive";
    case LW_DEADLINE_MISSED: return "deadline";
    case LW_SEQUENCE_ERROR: return "sequence";
    }
    return "?";
}

const char *lw_action_name(lw_action_t a)
{
    switch (a) {
    case LW_ACT_LOG: return "log";
    case LW_ACT_DEGRADE: return "degrade";
    case LW_ACT_RESTART: return "restart";
    case LW_ACT_WITHHOLD: return "withhold-watchdog";
    }
    return "?";
}

static int spawn_launch(lw_launch_t *l)
{
    char *argv[2] = { l->path, NULL };
    posix_spawnattr_t attr;
    pid_t pid;
    int rc = posix_spawnattr_init(&attr);

    if (rc != 0) {
        fprintf(stderr, "latewatchd: spawnattr: %s\n", strerror(rc));
        return -1;
    }
    /* Launch supervised tasks under the policy's derived type
     * "derive_type <our type> task <task type>". No-op without a policy. */
    if (secpol_posix_spawnattr_settypeid(NULL, &attr, "task", 0) == -1) {
        printf("latewatchd: secpol: no 'task' type derived from ours (%s); %s keeps our type\n",
               strerror(errno), l->name);
    }
    rc = posix_spawn(&pid, l->path, NULL, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);

    if (rc != 0) {
        fprintf(stderr, "latewatchd: spawn %s failed: %s\n", l->path, strerror(rc));
        l->pid = -1;
        return -1;
    }
    l->pid = pid;
    l->spawns++;
    printf("latewatchd: launched %s pid %d (spawn #%u)\n", l->name, (int)pid, l->spawns);
    return 0;
}

/* Asks lw_blackbox, if running, to freeze its trace ring. The send and
 * reply phases are bounded with TimerTimeout so a stuck recorder can never
 * stall supervision. Called with g_srv.lock held. */
static void blackbox_notify(const lw_event_t *e)
{
    lw_msg_incident_t m;
    lw_reply_incident_t r;
    uint64_t timeout = BLACKBOX_TIMEOUT_NS;

    if (g_bb_last != 0 && e->time_ns - g_bb_last < BLACKBOX_COOLDOWN_NS) {
        return;
    }
    g_bb_last = e->time_ns; /* also rate-limits connection attempts */
    if (g_bb_coid == -1) {
        g_bb_coid = name_open(LW_BLACKBOX_NAME, 0);
        if (g_bb_coid == -1) {
            return; /* recorder not running: nothing to do */
        }
    }
    memset(&m, 0, sizeof(m));
    m.type = LW_MSG_INCIDENT;
    m.version = LW_PROTOCOL_VERSION;
    m.pid = g_srv.slot[e->task].pid;
    memcpy(m.task, g_srv.slot[e->task].name, LW_NAME_MAX);
    m.kind = (uint8_t)e->kind;
    m.action = (uint8_t)e->action;
    m.from = e->from;
    m.to = e->to;
    m.strikes = e->strikes;
    m.observed_ns = e->observed_ns;
    m.limit_ns = e->limit_ns;

    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &timeout, NULL);
    if (MsgSend(g_bb_coid, &m, sizeof(m), &r, sizeof(r)) == -1) {
        printf("latewatchd: black box unavailable (%s)\n", strerror(errno));
        name_close(g_bb_coid);
        g_bb_coid = -1;
        return;
    }
    g_srv.last_incident = r.incident;
    printf("latewatchd: black box froze incident %d for %s\n", r.incident, m.task);
}

/* Carries out the action the core chose. Called with g_srv.lock held. */
static void act(const lw_event_t *e)
{
    lw_slot_t *sl = &g_srv.slot[e->task];

    g_srv.recent[g_srv.recent_total % LW_RECENT] = *e;
    g_srv.recent_total++;

    printf("latewatchd: %s %s cp %u->%u observed %.2f ms limit %.2f ms strikes %u -> %s\n",
           sl->name, lw_kind_name(e->kind), (unsigned)e->from, (unsigned)e->to,
           (double)e->observed_ns / 1e6, (double)e->limit_ns / 1e6, (unsigned)e->strikes,
           lw_action_name(e->action));

    blackbox_notify(e);

    switch (e->action) {
    case LW_ACT_LOG:
        break;
    case LW_ACT_DEGRADE:
        if (!sl->degraded && sl->pid > 0) {
            sl->degraded = true;
            if (kill(sl->pid, SIGUSR1) == -1) {
                printf("latewatchd: degrade signal to %d failed: %s\n", (int)sl->pid, strerror(errno));
            }
        }
        break;
    case LW_ACT_RESTART:
        if (sl->restart_pending) {
            break;
        }
        if (sl->launch < 0) {
            printf("latewatchd: %s was not launched by latewatchd; cannot restart\n", sl->name);
            break;
        }
        sl->restart_pending = true;
        lw_task_stop(&g_srv.core, e->task); /* no strikes while it is down */
        if (sl->pid > 0) {
            kill(sl->pid, SIGKILL);
        }
        break;
    case LW_ACT_WITHHOLD:
        if (!g_srv.watchdog_withheld) {
            g_srv.watchdog_withheld = true;
            printf("latewatchd: WATCHDOG KICKS WITHHELD: system reset expected\n");
        }
        break;
    }
}

static void drain_events(void)
{
    lw_event_t e;

    while (lw_next_event(&g_srv.core, &e)) {
        act(&e);
    }
}

static void reap_children(void)
{
    int st;
    pid_t pid;

    while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
        for (unsigned i = 0; i < g_srv.n_launch; i++) {
            lw_launch_t *l = &g_srv.launch[i];

            if (l->pid != pid) {
                continue;
            }
            printf("latewatchd: %s pid %d exited (%s %d); respawning\n", l->name, (int)pid,
                   WIFSIGNALED(st) ? "signal" : "status",
                   WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
            spawn_launch(l);
        }
    }
}

static int find_slot_by_name(const char *name)
{
    for (uint8_t i = 0; i < g_srv.core.n_tasks; i++) {
        if (strcmp(g_srv.slot[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_launch(const char *name)
{
    for (unsigned i = 0; i < g_srv.n_launch; i++) {
        if (strcmp(g_srv.launch[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void handle_register(rcvid_t rcvid, lw_msg_register_t *m, const struct _msg_info *info)
{
    lw_reply_register_t r;
    lw_ns_t now = lw_now();
    int id;

    /* Object type is our own type: "allow <client_t> <our type>:latewatch register;" */
    if (secpol_check_permission(info, secpol_type_id(), g_register_perm) == -1) {
        g_srv.denied_registrations++;
        printf("latewatchd: secpol DENIED registration from pid %d (%s)\n", (int)info->pid,
               strerror(errno));
        MsgError(rcvid, EPERM);
        return;
    }
    if (m->version != LW_PROTOCOL_VERSION) {
        MsgError(rcvid, EPROTO);
        return;
    }
    m->name[LW_NAME_MAX - 1u] = '\0';
    if (m->name[0] == '\0') {
        MsgError(rcvid, EINVAL);
        return;
    }

    id = find_slot_by_name(m->name);
    if (id >= 0) {
        lw_slot_t *sl = &g_srv.slot[id];

        if (sl->connected && !sl->restart_pending) {
            MsgError(rcvid, EBUSY); /* a live instance already owns this name */
            return;
        }
        lw_task_restarted(&g_srv.core, (uint8_t)id, now);
        printf("latewatchd: %s re-registered as pid %d (restart #%u, strikes kept: %u)\n",
               m->name, (int)info->pid, (unsigned)g_srv.core.tasks[id].restarts,
               (unsigned)g_srv.core.tasks[id].strikes);
    } else {
        uint8_t nid;

        if (lw_add_task(&g_srv.core, &m->cfg, &nid) != LW_OK) {
            MsgError(rcvid, EINVAL);
            return;
        }
        id = nid;
        memcpy(g_srv.slot[id].name, m->name, LW_NAME_MAX);
        g_srv.slot[id].launch = find_launch(m->name);
        lw_task_start(&g_srv.core, nid, now);
        printf("latewatchd: registered %s as task %d (pid %d)\n", m->name, id, (int)info->pid);
    }

    g_srv.slot[id].pid = info->pid;
    g_srv.slot[id].scoid = info->scoid;
    g_srv.slot[id].connected = true;
    g_srv.slot[id].restart_pending = false;
    g_srv.slot[id].degraded = false;

    r.task_id = id;
    MsgReply(rcvid, EOK, &r, sizeof(r));
}

/* A report is accepted only from the connection that registered the task. */
static bool owns(uint8_t task, int scoid)
{
    return task < g_srv.core.n_tasks && g_srv.slot[task].connected &&
           g_srv.slot[task].scoid == scoid;
}

static void handle_pulse(const struct _pulse *p)
{
    lw_ns_t now = lw_now();
    uint8_t task = LW_PULSE_TASK(p->value.sival_long);

    switch (p->code) {
    case LW_PULSE_TICK:
        reap_children();
        lw_tick(&g_srv.core, now);
        break;
    case LW_PULSE_CHECKPOINT:
        if (!owns(task, p->scoid)) {
            g_srv.rejected_pulses++;
            break;
        }
        lw_checkpoint(&g_srv.core, task, LW_PULSE_CP(p->value.sival_long), now);
        break;
    case LW_PULSE_ALIVE:
        if (!owns(task, p->scoid)) {
            g_srv.rejected_pulses++;
            break;
        }
        lw_alive(&g_srv.core, task, now);
        break;
    case _PULSE_CODE_DISCONNECT:
        for (uint8_t i = 0; i < g_srv.core.n_tasks; i++) {
            if (g_srv.slot[i].connected && g_srv.slot[i].scoid == p->scoid) {
                g_srv.slot[i].connected = false;
                printf("latewatchd: %s disconnected\n", g_srv.slot[i].name);
            }
        }
        ConnectDetach(p->scoid);
        break;
    default:
        break;
    }
    drain_events();
}

static int set_fifo_priority(int prio)
{
    struct sched_param sp = { .sched_priority = prio };

    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

static int start_tick_timer(int chid, int prio, long tick_us)
{
    struct sigevent ev;
    struct itimerspec its;
    timer_t timer;
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

    if (coid == -1) {
        return -1;
    }
    SIGEV_PULSE_INIT(&ev, coid, (short)prio, LW_PULSE_TICK, 0); /* prio validated to 1..254 */
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        return -1;
    }
    its.it_value.tv_sec = 0;
    its.it_value.tv_nsec = tick_us * 1000L;
    its.it_interval = its.it_value;
    return timer_settime(timer, 0, &its, NULL);
}

static void usage(void)
{
    fprintf(stderr, "usage: latewatchd [-p prio] [-t tick_us] [-s name=/path]...\n");
    exit(2);
}

int main(int argc, char **argv)
{
    int prio = 40;
    long tick_us = 1000;
    int opt;
    name_attach_t *att;

    setvbuf(stdout, NULL, _IOLBF, 0);

    {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_stop;          /* no SA_RESTART: MsgReceive returns EINTR */
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
    }

    while ((opt = getopt(argc, argv, "p:t:s:")) != -1) {
        switch (opt) {
        case 'p':
            prio = atoi(optarg);
            break;
        case 't':
            tick_us = atol(optarg);
            break;
        case 's': {
            char *eq = strchr(optarg, '=');
            lw_launch_t *l;

            if (eq == NULL || g_srv.n_launch >= LW_MAX_LAUNCH ||
                (size_t)(eq - optarg) >= LW_NAME_MAX || strlen(eq + 1) >= sizeof(l->path)) {
                usage();
            }
            l = &g_srv.launch[g_srv.n_launch++];
            memcpy(l->name, optarg, (size_t)(eq - optarg));
            l->name[eq - optarg] = '\0';
            strcpy(l->path, eq + 1);
            break;
        }
        default:
            usage();
        }
    }
    if (prio < 1 || prio > 254 || tick_us < 100 || tick_us > 1000000) {
        usage();
    }

    lw_init(&g_srv.core);
    g_srv.start_ns = lw_now();

    /* Open the policy once, while still privileged, as the default handle for
     * every later NULL-handle secpol call (type names, spawn types). Failing
     * here just means no policy file is present. */
    if (secpol_open(NULL, SECPOL_USE_AS_DEFAULT) == NULL && errno != EBUSY) {
        printf("latewatchd: secpol: no policy file (%s)\n", strerror(errno));
    }
    g_register_perm = secpol_get_permission(NULL, "latewatch", "register", 0);
    if (g_register_perm == NULL) {
        /* Fail closed: never accept registrations we cannot check. */
        perror("latewatchd: secpol_get_permission(latewatch, register)");
        return 1;
    }
    if (secpol_get_policy_id(&g_srv.policy_id) == -1) {
        g_srv.policy_id = 0;
    }

    if (set_fifo_priority(prio) != 0) {
        fprintf(stderr, "latewatchd: cannot set SCHED_FIFO %d (continuing)\n", prio);
    }
    att = name_attach(NULL, LW_SERVICE_NAME, 0);
    if (att == NULL) {
        perror("latewatchd: name_attach");
        return 1;
    }
    if (lw_status_start("/dev/latewatch/status") != 0) {
        perror("latewatchd: status resource manager");
        return 1;
    }
    if (start_tick_timer(att->chid, prio, tick_us) != 0) {
        perror("latewatchd: tick timer");
        return 1;
    }
    printf("latewatchd: ready  name=%s  prio=%d  tick=%ld us  status=/dev/latewatch/status\n",
           LW_SERVICE_NAME, prio, tick_us);

    for (unsigned i = 0; i < g_srv.n_launch; i++) {
        spawn_launch(&g_srv.launch[i]);
    }

    /* Initialisation is over: drop to the policy's "run" type, which keeps
     * only what the supervision loop needs. Not fatal without a policy. */
    if (secpol_transition_type(NULL, NULL, 0) == 0) {
        const char *t = secpol_get_type_name(NULL, secpol_type_id());

        snprintf(g_srv.secpol_type, sizeof(g_srv.secpol_type), "%s", t != NULL ? t : "?");
        printf("latewatchd: secpol: policy %u, now running as type %s\n",
               (unsigned)g_srv.policy_id, g_srv.secpol_type);
    } else {
        printf("latewatchd: secpol: no type transition (%s)\n", strerror(errno));
    }

    for (;;) {
        lw_rx_t msg;
        struct _msg_info info;
        rcvid_t rcvid;

        /* The signal may land on the status thread; the 1 ms tick pulse
         * still wakes this loop, so the flag is checked every iteration. */
        if (g_stop) {
            shutdown_launched();
            printf("latewatchd: shutdown complete\n");
            return 0;
        }
        rcvid = MsgReceive(att->chid, &msg, sizeof(msg), &info);

        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("latewatchd: MsgReceive");
            break;
        }

        pthread_mutex_lock(&g_srv.lock);
        if (rcvid == 0) {
            handle_pulse(&msg.pulse);
        } else if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0); /* name_open() handshake */
        } else if (msg.type > _IO_BASE && msg.type <= _IO_MAX) {
            MsgError(rcvid, ENOSYS);
        } else if (msg.type == LW_MSG_REGISTER && info.msglen >= (ssize_t)sizeof(msg.reg)) {
            handle_register(rcvid, &msg.reg, &info);
            drain_events();
        } else {
            MsgError(rcvid, EINVAL);
        }
        pthread_mutex_unlock(&g_srv.lock);
    }
    return 1;
}
