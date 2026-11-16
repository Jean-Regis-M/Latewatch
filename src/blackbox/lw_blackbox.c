/* SPDX-License-Identifier: MIT */
/*
 * lw_blackbox: a flight recorder for timing faults on QNX 8.0.
 *
 * The kernel tracer runs continuously in ring mode (libtracelog), recording
 * thread scheduling events. When latewatchd reports a violation, the ring is
 * stopped, which writes the history leading up to the fault to
 * <dir>/incident-NNN.kev, and recording restarts at once. The incident is
 * then analysed with libtraceparser: over the late window, was the task
 * running (its own overrun), ready but not running (another thread held the
 * CPU, and which one at what priority), or blocked/sleeping?
 *
 * Usage:
 *   lw_blackbox [-d dir] [-b buffers]       recorder daemon
 *   lw_blackbox -a file.kev pid window_ms   analyse an existing trace
 *   lw_blackbox -D file.kev                 dump raw thread events (debug)
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <sys/syspage.h>
#include <sys/trace.h>
#include <sys/tracelog.h>
#include <sys/traceparser.h>
#include <unistd.h>

#include "latewatch/blackbox.h"

/* ===================== analysis ===================== */

#define MAX_CPU 32
#define MAX_HOLD 24
#define TH_LAST ((int)_NTO_TRACE_THLAST)
#define N_STATES 21   /* DEAD..NET_REPLY; higher codes are create/destroy events */
#define MAX_NAMES 128

typedef struct {
    int pid, tid, prio;
    double ns;
} hold_t;

typedef struct {
    int pass;                   /* 1: find trace end, 2: account */
    int task_pid;
    double win_ns;
    double ns_per_cycle;
    uint64_t msb, t, t_end, t_prev, ws, we;
    uint32_t last_lsb;
    bool started;
    int task_state;             /* -1 unknown */
    struct { int pid, tid, prio; } run[MAX_CPU];
    double running, ready, unknown, blocked[_NTO_TRACE_THLAST + 1];
    hold_t hold[MAX_HOLD];
    unsigned nhold, events, dump_left;
    struct { int pid; char name[64]; } names[MAX_NAMES];
    unsigned nnames;
} an_t;

static const char *state_name(int s)
{
    static const char *n[] = { "DEAD", "RUNNING", "READY", "STOPPED", "SEND", "RECEIVE", "REPLY",
                               "STACK", "WAITTHREAD", "WAITPAGE", "SIGSUSPEND", "SIGWAITINFO",
                               "NANOSLEEP", "MUTEX", "CONDVAR", "JOIN", "INTR", "SEM", "WAITCTX",
                               "NET_SEND", "NET_REPLY" };
    return (s >= 0 && (size_t)s < sizeof(n) / sizeof(n[0])) ? n[s] : "OTHER";
}

static void credit(an_t *a, int pid, int tid, int prio, double ns)
{
    for (unsigned i = 0; i < a->nhold; i++) {
        if (a->hold[i].pid == pid && a->hold[i].tid == tid) {
            a->hold[i].ns += ns;
            return;
        }
    }
    if (a->nhold < MAX_HOLD) {
        a->hold[a->nhold++] = (hold_t){ pid, tid, prio, ns };
    }
}

/* Accounts the constant-state interval [t_prev, t) clipped to the window. */
static void sweep(an_t *a, uint64_t t)
{
    uint64_t lo = a->t_prev > a->ws ? a->t_prev : a->ws;
    uint64_t hi = t < a->we ? t : a->we;

    if (a->t_prev != 0 && hi > lo) {
        double ns = (double)(hi - lo) * a->ns_per_cycle;

        if (a->task_state == STATE_RUNNING) {
            a->running += ns;
        } else if (a->task_state == STATE_READY) {
            a->ready += ns;
            for (int c = 0; c < MAX_CPU; c++) {
                if (a->run[c].pid != 0 && a->run[c].pid != a->task_pid) {
                    credit(a, a->run[c].pid, a->run[c].tid, a->run[c].prio, ns);
                }
            }
        } else if (a->task_state < 0) {
            a->unknown += ns;
        } else if (a->task_state <= TH_LAST) {
            a->blocked[a->task_state] += ns;
        }
    }
    a->t_prev = t;
}

static int on_thread(struct traceparser_state *st, void *ud, unsigned header, unsigned time,
                     unsigned *buf, unsigned len)
{
    an_t *a = ud;
    int ev = (int)_NTO_TRACE_GETEVENT(header);
    int cpu = (int)_NTO_TRACE_GETCPU(header);

    if (a->ns_per_cycle == 0.0) {
        unsigned l;
        const struct syspage_entry *sp = traceparser_get_info(st, _TRACEPARSER_INFO_SYSPAGE, &l);
        uint64_t cps = sp != NULL ? _SYSPAGE_ENTRY(sp, qtime)->cycles_per_sec : 0;

        a->ns_per_cycle = cps != 0 ? 1e9 / (double)cps : 1.0;
    }
    /* Events are sorted; rebuild 64-bit time from the 32-bit low word. */
    if (a->started && time < a->last_lsb) {
        a->msb++;
    }
    a->started = true;
    a->last_lsb = time;
    a->t = (a->msb << 32) | time;

    if (a->dump_left > 0) {
        a->dump_left--;
        printf("t=%llu cpu=%d ev=%d(%s) len=%u buf=%u %u %u %u\n", (unsigned long long)a->t, cpu, ev,
               state_name(ev), len, len > 0 ? buf[0] : 0, len > 1 ? buf[1] : 0, len > 2 ? buf[2] : 0,
               len > 3 ? buf[3] : 0);
    }
    if (a->pass == 1) {
        a->t_end = a->t;
        return 0;
    }

    sweep(a, a->t);
    if (a->t >= a->ws && a->t <= a->we) {
        a->events++;
    }
    if (len >= 2 && cpu < MAX_CPU) {
        int pid = (int)buf[0], tid = (int)buf[1], prio = len >= 3 ? (int)buf[2] : -1;

        if (ev == STATE_RUNNING) {
            a->run[cpu].pid = pid;
            a->run[cpu].tid = tid;
            a->run[cpu].prio = prio;
        }
        /* Codes above NET_REPLY (create, destroy, ...) are not scheduling states. */
        if (pid == a->task_pid && tid == 1 && ev < N_STATES) {
            a->task_state = ev;
        }
    }
    return 0;
}

/* PROCCREATE_NAME: ppid, pid, then the NUL-terminated executable path. Kept
 * so processes that have exited by analysis time can still be named. */
static int on_procname(struct traceparser_state *st, void *ud, unsigned header, unsigned time,
                       unsigned *buf, unsigned len)
{
    an_t *a = ud;
    (void)st; (void)header; (void)time;
    if (a->pass != 1 || len < 3 || a->nnames >= MAX_NAMES) {
        return 0;
    }
    size_t max = (size_t)(len - 2u) * sizeof(unsigned);
    const char *s = (const char *)&buf[2];
    size_t n = strnlen(s, max);
    if (n >= sizeof(a->names[0].name)) {
        s += n - (sizeof(a->names[0].name) - 1u); /* keep the tail: the program name */
        n = sizeof(a->names[0].name) - 1u;
    }
    a->names[a->nnames].pid = (int)buf[1];
    memcpy(a->names[a->nnames].name, s, n);
    a->names[a->nnames].name[n] = '\0';
    a->nnames++;
    return 0;
}

static int parse_pass(an_t *a, const char *path)
{
    struct traceparser_state *st = traceparser_init(NULL);
    int rc;

    if (st == NULL) {
        return -1;
    }
    traceparser_sort(st, _TRACEPARSER_SORT);
    traceparser_cs_range(st, a, on_thread, _NTO_TRACE_THREAD, _NTO_TRACE_THFIRST, _NTO_TRACE_THLAST);
    traceparser_cs(st, a, on_procname, _NTO_TRACE_PROCESS, _NTO_TRACE_PROCCREATE_NAME);
    a->msb = 0;
    a->started = false;
    rc = traceparser(st, a, path);
    traceparser_destroy(&st);
    return rc;
}

static void exe_name(int pid, char *out, size_t cap)
{
    char path[48];
    int fd;
    ssize_t n;

    snprintf(out, cap, "?");
    snprintf(path, sizeof(path), "/proc/%d/exefile", pid);
    fd = open(path, O_RDONLY);
    if (fd == -1) {
        return;
    }
    n = read(fd, out, cap - 1u);
    close(fd);
    if (n > 0) {
        out[n] = '\0';
        char *nl = strchr(out, '\n');
        if (nl != NULL) {
            *nl = '\0';
        }
    } else {
        snprintf(out, cap, "?");
    }
}

static int cmp_hold(const void *x, const void *y)
{
    double a = ((const hold_t *)x)->ns, b = ((const hold_t *)y)->ns;
    return (a < b) - (a > b);
}

/* Writes a human-readable verdict for the last win_ms of the trace. */
static int analyse(const char *path, int pid, double win_ms, FILE *out)
{
    an_t a;
    double ms, total;
    int top = -1;
    double top_ns = 0.0;

    memset(&a, 0, sizeof(a));
    a.task_pid = pid;
    a.win_ns = win_ms * 1e6;
    a.task_state = -1;

    a.pass = 1;
    if (parse_pass(&a, path) != 0 || a.t_end == 0) {
        fprintf(out, "analysis: could not parse %s\n", path);
        return -1;
    }
    a.pass = 2;
    a.we = a.t_end;
    {
        double cycles = a.win_ns / a.ns_per_cycle;
        a.ws = (cycles >= (double)a.t_end) ? 1u : a.t_end - (uint64_t)cycles;
    }
    a.t_prev = 0;
    a.task_state = -1;
    parse_pass(&a, path);
    sweep(&a, a.we);

    total = a.running + a.ready + a.unknown;
    for (int s = 0; s <= TH_LAST; s++) {
        total += a.blocked[s];
        if (a.blocked[s] > top_ns) {
            top_ns = a.blocked[s];
            top = s;
        }
    }
    ms = total / 1e6;
    fprintf(out, "window: last %.2f ms of trace (%u thread events in window)\n", ms, a.events);
    if (total <= 0.0) {
        fprintf(out, "verdict: NO DATA - task pid %d has no thread events in the trace\n", pid);
        return 0;
    }
    fprintf(out, "  task running  %7.2f ms  %5.1f%%\n", a.running / 1e6, 100.0 * a.running / total);
    fprintf(out, "  task ready    %7.2f ms  %5.1f%%  (wanted a CPU, did not get one)\n", a.ready / 1e6,
            100.0 * a.ready / total);
    if (top >= 0) {
        fprintf(out, "  task blocked  %7.2f ms  %5.1f%%  (mostly %s)\n", top_ns / 1e6,
                100.0 * top_ns / total, state_name(top));
    }
    if (a.unknown > 0.0) {
        fprintf(out, "  state unknown %7.2f ms  %5.1f%%  (before the task's first event in the ring)\n",
                a.unknown / 1e6, 100.0 * a.unknown / total);
    }

    if (a.ready >= 0.3 * total && a.nhold > 0) {
        qsort(a.hold, a.nhold, sizeof(a.hold[0]), cmp_hold);
        fprintf(out, "verdict: INTERFERENCE - the task was ready but not running for %.2f ms; "
                     "the CPUs were held by:\n", a.ready / 1e6);
        for (unsigned i = 0; i < a.nhold && i < 5; i++) {
            char name[96];

            name[0] = '\0';
            for (unsigned k = a.nnames; k-- > 0;) {
                if (a.names[k].pid == a.hold[i].pid) {
                    snprintf(name, sizeof(name), "%s", a.names[k].name);
                    break;
                }
            }
            if (name[0] == '\0') {
                exe_name(a.hold[i].pid, name, sizeof(name));
            }
            fprintf(out, "    pid %d tid %d prio %d  %-40s %.2f ms\n", a.hold[i].pid, a.hold[i].tid,
                    a.hold[i].prio, name, a.hold[i].ns / 1e6);
        }
    } else if (a.running >= 0.6 * total) {
        fprintf(out, "verdict: SELF OVERRUN - the task was on a CPU for %.0f%% of the window; "
                     "the delay is in its own computation, not CPU contention\n",
                100.0 * a.running / total);
    } else if (top >= 0 && top_ns >= 0.5 * total) {
        fprintf(out, "verdict: BLOCKED - the task spent %.2f ms in %s; it stopped making progress "
                     "without competing for the CPU\n", top_ns / 1e6, state_name(top));
    } else {
        fprintf(out, "verdict: MIXED - no single cause dominates the window\n");
    }
    return 0;
}

/* ===================== recorder ===================== */

static const char *g_dir = "/tmp/latewatch";
static int g_nbufs = 64;
static tracelog_instance_t *g_inst;
static pthread_t g_thr;
static int g_fd = -1;
static char g_ring_path[256];
static volatile sig_atomic_t g_stop;

static ssize_t write_cb(void *cookie, const char *data, size_t sz)
{
    return write(*(int *)cookie, data, sz);
}

static void *trace_thread(void *arg)
{
    (void)arg;
    tracelog_start(g_inst, 1); /* returns after tracelog_stop() */
    return NULL;
}

static int capture_start(void)
{
    snprintf(g_ring_path, sizeof(g_ring_path), "%s/ring.kev", g_dir);
    g_fd = open(g_ring_path, O_CREAT | O_TRUNC | O_WRONLY, 0640);
    if (g_fd == -1 || tracelog_instance_init(&g_inst) != EOK) {
        return -1;
    }
    tracelog_setwriter(g_inst, write_cb, NULL, &g_fd);
    tracelog_setringmode(g_inst, 1);
    tracelog_setbuffers(g_inst, NULL, g_nbufs);
    tracelog_setattribute(g_inst, "LATEWATCH", "blackbox ring");

    /* Only scheduling and naming events, in wide mode (pid, tid, priority). */
    TraceEvent((int)_NTO_TRACE_DELALLCLASSES);
    TraceEvent((int)_NTO_TRACE_ADDCLASS, _NTO_TRACE_THREAD);
    TraceEvent((int)_NTO_TRACE_ADDCLASS, _NTO_TRACE_PROCESS);
    TraceEvent((int)_NTO_TRACE_SETALLCLASSESWIDE);

    return pthread_create(&g_thr, NULL, trace_thread, NULL) == 0 ? 0 : -1;
}

/* Stops the ring (flushing it to disk) and keeps the file as an incident. */
static int capture_freeze(int n, char *kev, size_t cap)
{
    tracelog_stop(g_inst);
    pthread_join(g_thr, NULL);
    tracelog_instance_destroy(g_inst);
    g_inst = NULL;
    close(g_fd);
    g_fd = -1;
    snprintf(kev, cap, "%s/incident-%03d.kev", g_dir, n);
    return rename(g_ring_path, kev);
}

static const char *kind_name(unsigned k)
{
    return k == LW_ALIVE_MISSED ? "alive" : k == LW_DEADLINE_MISSED ? "deadline" : "sequence";
}

static void on_stop(int sig)
{
    (void)sig;
    g_stop = 1;
}

static int recorder(void)
{
    name_attach_t *att;
    int incidents = 0;
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    mkdir(g_dir, 0750);
    if (tracelog_acquire() != EOK) {
        fprintf(stderr, "lw_blackbox: kernel trace is in use by another tool\n");
        return 1;
    }
    att = name_attach(NULL, LW_BLACKBOX_NAME, 0);
    if (att == NULL) {
        perror("lw_blackbox: name_attach");
        tracelog_release();
        return 1;
    }
    if (capture_start() != 0) {
        perror("lw_blackbox: trace capture start");
        tracelog_release();
        return 1;
    }
    printf("lw_blackbox: recording (ring of %d buffers) into %s\n", g_nbufs, g_dir);

    while (!g_stop) {
        union {
            uint16_t type;
            struct _pulse pulse;
            lw_msg_incident_t inc;
        } m;
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(att->chid, &m, sizeof(m), &info);

        if (rcvid == -1) {
            continue; /* EINTR on SIGTERM */
        }
        if (rcvid == 0) {
            if (m.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(m.pulse.scoid);
            }
            continue;
        }
        if (m.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (m.type != LW_MSG_INCIDENT || info.msglen < (ssize_t)sizeof(m.inc)) {
            MsgError(rcvid, EINVAL);
            continue;
        }

        lw_msg_incident_t inc = m.inc;
        lw_reply_incident_t r = { .incident = ++incidents };
        char kev[300], txt[300];

        MsgReply(rcvid, EOK, &r, sizeof(r)); /* never keep the supervisor waiting */
        /* The receive raised us to latewatchd's priority; analysis is not
         * time critical, so drop back below the supervised tasks. */
        pthread_setschedprio(pthread_self(), 10);

        inc.task[LW_NAME_MAX - 1u] = '\0';
        if (capture_freeze(incidents, kev, sizeof(kev)) != 0) {
            perror("lw_blackbox: freeze");
        }
        capture_start(); /* resume recording before the slow analysis */

        snprintf(txt, sizeof(txt), "%s/incident-%03d.txt", g_dir, incidents);
        FILE *out = fopen(txt, "w");
        if (out != NULL) {
            fprintf(out, "incident %d  task %s (pid %d)  %s violation cp %u->%u  observed %.2f ms  "
                         "limit %.2f ms  strikes %u\ntrace: %s\n",
                    incidents, inc.task, (int)inc.pid, kind_name(inc.kind), inc.from, inc.to,
                    (double)inc.observed_ns / 1e6, (double)inc.limit_ns / 1e6, inc.strikes, kev);
            analyse(kev, inc.pid, (double)inc.observed_ns / 1e6, out);
            fclose(out);
            printf("lw_blackbox: incident %d written to %s\n", incidents, txt);
        }
    }

    if (g_inst != NULL) {
        tracelog_stop(g_inst);
        pthread_join(g_thr, NULL);
    }
    tracelog_release();
    printf("lw_blackbox: stopped\n");
    return 0;
}

int main(int argc, char **argv)
{
    int opt;

    setvbuf(stdout, NULL, _IOLBF, 0);
    while ((opt = getopt(argc, argv, "d:b:a:D:")) != -1) {
        switch (opt) {
        case 'd': g_dir = optarg; break;
        case 'b': g_nbufs = atoi(optarg); break;
        case 'a':
            if (optind + 1 >= argc) {
                fprintf(stderr, "usage: lw_blackbox -a file.kev pid window_ms\n");
                return 2;
            }
            return analyse(optarg, atoi(argv[optind]), atof(argv[optind + 1]), stdout) == 0 ? 0 : 1;
        case 'D': {
            an_t a;

            memset(&a, 0, sizeof(a));
            a.pass = 1;
            a.dump_left = 40;
            return parse_pass(&a, optarg) == 0 ? 0 : 1;
        }
        default:
            fprintf(stderr, "usage: lw_blackbox [-d dir] [-b bufs] | -a file.kev pid window_ms | -D file.kev\n");
            return 2;
        }
    }
    if (g_nbufs < 4 || g_nbufs > 4096) {
        g_nbufs = 64;
    }
    return recorder();
}
