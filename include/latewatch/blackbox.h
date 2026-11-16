/* SPDX-License-Identifier: MIT */
/* Protocol between latewatchd and lw_blackbox (the timing-fault recorder). */
#ifndef LATEWATCH_BLACKBOX_H
#define LATEWATCH_BLACKBOX_H

#include <stdint.h>
#include <sys/iomsg.h>

#include "latewatch/protocol.h"

#define LW_BLACKBOX_NAME "latewatch-blackbox"

enum { LW_MSG_INCIDENT = _IO_MAX + 2 };

typedef struct {
    uint16_t type;          /* LW_MSG_INCIDENT */
    uint16_t version;       /* LW_PROTOCOL_VERSION */
    int32_t pid;            /* supervised task */
    char task[LW_NAME_MAX];
    uint8_t kind;           /* lw_kind_t */
    uint8_t action;         /* lw_action_t */
    uint8_t from, to, strikes;
    uint8_t reserved[3];
    uint64_t observed_ns;
    uint64_t limit_ns;
} lw_msg_incident_t;

typedef struct {
    int32_t incident;       /* number of the incident file being written */
} lw_reply_incident_t;

#endif
