/* SPDX-License-Identifier: MIT */
#include "latewatch/client.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "latewatch/protocol.h"

static int own_priority(void)
{
    struct sched_param p;
    int policy;

    if (pthread_getschedparam(pthread_self(), &policy, &p) != 0) {
        return 10;
    }
    return p.sched_priority;
}

int lw_client_register(lw_client_t *c, const char *name, const lw_task_config_t *cfg)
{
    lw_msg_register_t m;
    lw_reply_register_t r;
    size_t len;

    if (c == NULL || name == NULL || cfg == NULL) {
        errno = EINVAL;
        return -1;
    }
    c->coid = -1;
    len = strlen(name);
    if (len == 0 || len >= LW_NAME_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }

    memset(&m, 0, sizeof(m));
    m.type = LW_MSG_REGISTER;
    m.version = LW_PROTOCOL_VERSION;
    memcpy(m.name, name, len + 1u);
    m.cfg = *cfg;

    c->coid = name_open(LW_SERVICE_NAME, 0);
    if (c->coid == -1) {
        return -1;
    }
    if (MsgSend(c->coid, &m, sizeof(m), &r, sizeof(r)) == -1) {
        int saved = errno;

        name_close(c->coid);
        c->coid = -1;
        errno = saved;
        return -1;
    }
    c->task = (uint8_t)r.task_id;
    c->prio = own_priority();
    return 0;
}

int lw_client_checkpoint(const lw_client_t *c, uint8_t cp)
{
    if (c == NULL || c->coid == -1) {
        errno = EBADF;
        return -1;
    }
    return MsgSendPulse(c->coid, c->prio, LW_PULSE_CHECKPOINT, LW_PULSE_VALUE(c->task, cp));
}

int lw_client_alive(const lw_client_t *c)
{
    if (c == NULL || c->coid == -1) {
        errno = EBADF;
        return -1;
    }
    return MsgSendPulse(c->coid, c->prio, LW_PULSE_ALIVE, LW_PULSE_VALUE(c->task, 0));
}

void lw_client_close(lw_client_t *c)
{
    if (c != NULL && c->coid != -1) {
        name_close(c->coid);
        c->coid = -1;
    }
}
