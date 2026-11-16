/* SPDX-License-Identifier: MIT */
/*
 * lw_rogue: a misbehaving client used by the system tests.
 *
 *   lw_rogue forge [n]   send n forged checkpoint pulses for task 0 from an
 *                        unregistered connection (latewatchd must reject them)
 *   lw_rogue hog [ms] [prio]  busy-loop on every CPU at SCHED_FIFO prio
 *                        (default 100 ms at 30) to starve lower priorities
 *   lw_rogue register    try to register; denied when the security policy
 *                        does not grant this process type latewatch:register
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <sys/syspage.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "latewatch/client.h"
#include "latewatch/protocol.h"

static int hog_ms, hog_prio;

static void *hog_thread(void *arg)
{
    struct sched_param sp = { .sched_priority = hog_prio };
    struct timespec now, end;

    (void)arg;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    clock_gettime(CLOCK_MONOTONIC, &end);
    end.tv_sec += hog_ms / 1000;
    end.tv_nsec += (long)(hog_ms % 1000) * 1000000L;
    if (end.tv_nsec >= 1000000000L) {
        end.tv_sec++;
        end.tv_nsec -= 1000000000L;
    }
    do {
        clock_gettime(CLOCK_MONOTONIC, &now);
    } while (now.tv_sec < end.tv_sec || (now.tv_sec == end.tv_sec && now.tv_nsec < end.tv_nsec));
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "forge") == 0) {
        int n = argc >= 3 ? atoi(argv[2]) : 10;
        int coid = name_open(LW_SERVICE_NAME, 0);

        if (coid == -1) {
            perror("lw_rogue: name_open");
            return 1;
        }
        for (int i = 0; i < n; i++) {
            /* Claims task 0 reached checkpoint 0; scoid will not match. */
            MsgSendPulse(coid, 10, LW_PULSE_CHECKPOINT, LW_PULSE_VALUE(0, 0));
        }
        printf("lw_rogue: sent %d forged checkpoint pulses for task 0\n", n);
        name_close(coid);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "hog") == 0) {
        /* One SCHED_FIFO busy thread per CPU, above the plant (20) and below
         * latewatchd (40): starves the plant, never the supervisor. */
        int ms = argc >= 3 ? atoi(argv[2]) : 100;
        int prio = argc >= 4 ? atoi(argv[3]) : 30;
        int ncpu = _syspage_ptr->num_cpu;
        pthread_t t[32];
        hog_ms = ms;
        hog_prio = prio;
        if (ncpu > 32) {
            ncpu = 32;
        }
        for (int i = 1; i < ncpu; i++) {
            pthread_create(&t[i], NULL, hog_thread, NULL);
        }
        printf("lw_rogue: hogging %d CPU(s) for %d ms at FIFO priority %d\n", ncpu, ms, prio);
        hog_thread(NULL);
        for (int i = 1; i < ncpu; i++) {
            pthread_join(t[i], NULL);
        }
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "register") == 0) {
        lw_task_config_t cfg;
        lw_client_t c;

        memset(&cfg, 0, sizeof(cfg));
        cfg.degrade_after = cfg.restart_after = cfg.withhold_after = 1;
        cfg.recover_after = 1;
        if (lw_client_register(&c, "rogue", &cfg) == -1) {
            printf("lw_rogue: registration refused: %s\n", strerror(errno));
            return 2;
        }
        printf("lw_rogue: registration ACCEPTED as task %u\n", (unsigned)c.task);
        lw_client_close(&c);
        return 0;
    }

    fprintf(stderr, "usage: lw_rogue forge [n] | register\n");
    return 64;
}
