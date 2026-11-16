/* SPDX-License-Identifier: MIT */
/*
 * Read-only resource manager publishing live supervision state, so any
 * process (or a person with `cat`) can inspect it through the filesystem.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
/* iofunc.h must precede dispatch.h so RESMGR_OCB_T is iofunc_ocb_t, not void. */
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/stat.h>
#include <secpol/secpol.h>

#include "server.h"

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t status_attr;
static char render_buf[8192];

static double ms(lw_ns_t ns)
{
    return (double)ns / 1e6;
}

static const char *slot_state(const lw_slot_t *sl, const lw_task_t *t)
{
    if (sl->restart_pending) {
        return "restarting";
    }
    if (!sl->connected) {
        return "gone";
    }
    if (!t->started) {
        return "stopped";
    }
    return sl->degraded ? "degraded" : "ok";
}

size_t lw_status_render(char *buf, size_t cap)
{
    size_t n = 0;
    int w;
    lw_ns_t now = lw_now();

#define EMIT(...)                                                   \
    do {                                                            \
        w = snprintf(buf + n, cap - n, __VA_ARGS__);                \
        if (w < 0) { return n; }                                    \
        n += ((size_t)w < cap - n) ? (size_t)w : cap - n - 1u;      \
    } while (0)

    EMIT("latewatch supervisor  uptime %.1f s  watchdog %s  rejected-pulses %llu\n",
         ms(now - g_srv.start_ns) / 1000.0, g_srv.watchdog_withheld ? "WITHHELD" : "kicking",
         (unsigned long long)g_srv.rejected_pulses);
    EMIT("security policy %u  type %s  denied-registrations %llu  last-incident %d\n",
         (unsigned)g_srv.policy_id, g_srv.secpol_type,
         (unsigned long long)g_srv.denied_registrations, g_srv.last_incident);
    EMIT("%-3s %-16s %-7s %-10s %-3s %-7s %-8s\n", "ID", "NAME", "PID", "STATE", "CP", "STRIKES",
         "RESTARTS");
    for (uint8_t i = 0; i < g_srv.core.n_tasks; i++) {
        const lw_slot_t *sl = &g_srv.slot[i];
        const lw_task_t *t = &g_srv.core.tasks[i];

        EMIT("%-3u %-16s %-7d %-10s %-3u %-7u %-8u\n", (unsigned)i, sl->name, (int)sl->pid,
             slot_state(sl, t), (unsigned)t->cp, (unsigned)t->strikes, (unsigned)t->restarts);
    }

    EMIT("\nrecent violations (oldest first, %llu total):\n",
         (unsigned long long)g_srv.recent_total);
    uint64_t first = g_srv.recent_total > LW_RECENT ? g_srv.recent_total - LW_RECENT : 0;
    for (uint64_t k = first; k < g_srv.recent_total; k++) {
        const lw_event_t *e = &g_srv.recent[k % LW_RECENT];

        EMIT("  t=%9.1f ms  %-12s %-9s cp %u->%u  observed %.2f ms  limit %.2f ms  strikes %u  -> %s\n",
             ms(e->time_ns - g_srv.start_ns), g_srv.slot[e->task].name, lw_kind_name(e->kind),
             (unsigned)e->from, (unsigned)e->to, ms(e->observed_ns), ms(e->limit_ns),
             (unsigned)e->strikes, lw_action_name(e->action));
    }
#undef EMIT
    return n;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    size_t len;
    size_t nbytes = 0;

    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    pthread_mutex_lock(&g_srv.lock);
    len = lw_status_render(render_buf, sizeof(render_buf));
    pthread_mutex_unlock(&g_srv.lock);

    if (ocb->offset >= 0 && (size_t)ocb->offset < len) {
        nbytes = len - (size_t)ocb->offset;
        if (nbytes > msg->i.nbytes) {
            nbytes = msg->i.nbytes;
        }
    }
    _IO_SET_READ_NBYTES(ctp, (long)nbytes);
    if (nbytes == 0) {
        return _RESMGR_NPARTS(0);
    }
    SETIOV(ctp->iov, render_buf + ocb->offset, nbytes);
    ocb->offset += (off_t)nbytes;
    return _RESMGR_NPARTS(1);
}

static void *status_loop(void *arg)
{
    dispatch_t *dpp = arg;
    resmgr_context_t *ctp = resmgr_context_alloc(dpp);

    while (ctp != NULL) {
        ctp = resmgr_block(ctp);
        if (ctp == NULL) {
            break;
        }
        resmgr_handler(ctp);
    }
    return NULL;
}

int lw_status_start(const char *path)
{
    dispatch_t *dpp = dispatch_create();
    resmgr_attr_t rattr;
    pthread_t thr;

    if (dpp == NULL) {
        return -1;
    }
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    iofunc_attr_init(&status_attr, S_IFREG | 0444, NULL, NULL);

    /* Same as resmgr_attach(), but a policy "mount_point" rule may set the
     * path's owner, mode and ACL. Identical behaviour without a policy. */
    if (secpol_resmgr_attach(NULL, dpp, &rattr, path, _FTYPE_ANY, 0, &connect_funcs, &io_funcs,
                             &status_attr, NULL) == -1) {
        return -1;
    }
    return pthread_create(&thr, NULL, status_loop, dpp) == 0 ? 0 : -1;
}
