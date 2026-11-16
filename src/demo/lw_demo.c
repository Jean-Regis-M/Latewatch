/* SPDX-License-Identifier: MIT */
/*
 * lw_demo: a 10 ms periodic control loop (sense -> compute -> actuate)
 * supervised by latewatchd, with faults that can be injected by signal:
 *
 *   SIGUSR2  overrun: the next 8 compute steps take 15 ms longer
 *   SIGHUP   sequence: skip the compute step once (sense -> actuate)
 *   SIGTTIN  stall: stop reporting for 300 ms
 *
 * latewatchd sends SIGUSR1 when it decides to degrade this task.
 * The work is simulated with busy-waits; this is a demonstration plant,
 * not a real controller.
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "latewatch/client.h"

#define MS(x) ((lw_ns_t)(x) * 1000000u)
#define PERIOD_NS MS(10)

enum { CP_SENSE = 0, CP_COMPUTE = 1, CP_ACTUATE = 2 };

static volatile sig_atomic_t overrun_cycles;
static volatile sig_atomic_t skip_compute;
static volatile sig_atomic_t stall_request;
static volatile sig_atomic_t degraded;

static void on_signal(int sig)
{
    switch (sig) {
    case SIGUSR2: overrun_cycles = 8; break;
    case SIGHUP: skip_compute = 1; break;
    case SIGTTIN: stall_request = 1; break;
    case SIGUSR1: degraded = 1; break;
    default: break;
    }
}

static lw_ns_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (lw_ns_t)ts.tv_sec * 1000000000u + (lw_ns_t)ts.tv_nsec;
}

static void busy_for(lw_ns_t ns)
{
    lw_ns_t end = now_ns() + ns;

    while (now_ns() < end) {
    }
}

static void to_timespec(lw_ns_t ns, struct timespec *ts)
{
    ts->tv_sec = (time_t)(ns / 1000000000u);
    ts->tv_nsec = (long)(ns % 1000000000u);
}

int main(void)
{
    lw_task_config_t cfg;
    lw_client_t c;
    struct sigaction sa;
    struct sched_param sp = { .sched_priority = 20 };
    lw_ns_t next;
    unsigned cycle = 0;
    int was_degraded = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTTIN, &sa, NULL);

    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    memset(&cfg, 0, sizeof(cfg));
    cfg.alive_period_ns = MS(100);
    cfg.alive_tolerance_ns = MS(20);
    cfg.initial_cp = CP_ACTUATE;          /* the first report is sense */
    cfg.n_transitions = 3;
    /* Limits leave wide margins (sense 0.2 ms vs 5 ms, compute 1 ms vs 8 ms,
     * period 10 ms vs 30 ms) so that only injected faults cross them, even in
     * a VM where the host can delay a vCPU by several milliseconds. */
    cfg.transitions[0] = (lw_transition_t){ CP_ACTUATE, CP_SENSE, MS(30) };
    cfg.transitions[1] = (lw_transition_t){ CP_SENSE, CP_COMPUTE, MS(5) };
    cfg.transitions[2] = (lw_transition_t){ CP_COMPUTE, CP_ACTUATE, MS(8) };
    /* A few strikes of tolerance before each rung, so occasional host
     * scheduling delays in a VM do not trigger a restart on their own. */
    cfg.degrade_after = 3;
    cfg.restart_after = 6;
    cfg.withhold_after = 12;
    cfg.recover_after = 600;              /* about 2 s of clean cycles clears strikes */

    if (lw_client_register(&c, "demo-plant", &cfg) == -1) {
        fprintf(stderr, "lw_demo: register failed: %s\n", strerror(errno));
        return 1;
    }
    printf("lw_demo: pid %d registered as task %u; period 10 ms\n", (int)getpid(), (unsigned)c.task);

    next = now_ns();
    for (;;) {
        struct timespec ts;

        next += PERIOD_NS;

        if (stall_request) {
            stall_request = 0;
            printf("lw_demo: FAULT stall 300 ms\n");
            to_timespec(MS(300), &ts);
            nanosleep(&ts, NULL);
            next = now_ns() + PERIOD_NS;
        }

        lw_client_checkpoint(&c, CP_SENSE);
        busy_for(MS(1) / 5u);                       /* sense: 0.2 ms */

        if (skip_compute) {
            skip_compute = 0;
            printf("lw_demo: FAULT skipped compute step\n");
        } else {
            lw_client_checkpoint(&c, CP_COMPUTE);
            if (overrun_cycles > 0) {
                overrun_cycles--;
                printf("lw_demo: FAULT compute overrun (+15 ms)\n");
                busy_for(MS(16));
            } else {
                busy_for(MS(1));                    /* compute: 1 ms */
            }
        }

        lw_client_checkpoint(&c, CP_ACTUATE);
        busy_for(MS(1) / 5u);                       /* actuate: 0.2 ms */

        if (degraded && !was_degraded) {
            was_degraded = 1;
            printf("lw_demo: supervisor requested DEGRADED mode\n");
        }
        if (++cycle % 5u == 0u) {
            lw_client_alive(&c);
        }

        to_timespec(next, &ts);
        /* QNX defines TIMER_ABSTIME as an unsigned bit flag; the API takes int. */
        while (clock_nanosleep(CLOCK_MONOTONIC, (int)TIMER_ABSTIME, &ts, NULL) == EINTR) {
        }
    }
}
