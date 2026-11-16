/* SPDX-License-Identifier: MIT */
/*
 * Wire protocol between supervised tasks and latewatchd.
 *
 * Registration is a synchronous QNX message (MsgSend) on the channel that
 * latewatchd publishes with name_attach(). Checkpoint and alive reports are
 * pulses (MsgSendPulse): they never block the supervised task, and each pulse
 * carries the kernel-filled scoid of its connection, which latewatchd uses
 * to reject reports for a task registered on a different connection.
 */
#ifndef LATEWATCH_PROTOCOL_H
#define LATEWATCH_PROTOCOL_H

#include <stdint.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>

#include "lw_core.h"

#define LW_SERVICE_NAME "latewatch"
#define LW_PROTOCOL_VERSION 1u
#define LW_NAME_MAX 24u

/* Message types sit above the _IO_* range that name_attach channels also receive. */
enum { LW_MSG_REGISTER = _IO_MAX + 1 };

enum {
    LW_PULSE_CHECKPOINT = _PULSE_CODE_MINAVAIL + 1, /* value: task << 8 | checkpoint */
    LW_PULSE_ALIVE,                                 /* value: task */
    LW_PULSE_TICK                                   /* internal timer pulse */
};

typedef struct {
    uint16_t type;          /* LW_MSG_REGISTER */
    uint16_t version;       /* LW_PROTOCOL_VERSION */
    uint32_t reserved;
    char name[LW_NAME_MAX]; /* NUL-terminated; a restarted task re-registers under the same name */
    lw_task_config_t cfg;
} lw_msg_register_t;

typedef struct {
    int32_t task_id;
} lw_reply_register_t;

#define LW_PULSE_VALUE(task, cp) ((long)(((unsigned long)(task) << 8) | (unsigned long)(cp)))
#define LW_PULSE_TASK(v) ((uint8_t)(((unsigned long)(v) >> 8) & 0xFFu))
#define LW_PULSE_CP(v) ((uint8_t)((unsigned long)(v) & 0xFFu))

#endif
