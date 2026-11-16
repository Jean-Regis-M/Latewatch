/* SPDX-License-Identifier: MIT */
/* State shared between the supervision thread and the status resource manager. */
#ifndef LW_SERVER_H
#define LW_SERVER_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "latewatch/protocol.h"
#include "lw_core.h"

#define LW_MAX_LAUNCH 8u
#define LW_RECENT 16u

typedef struct {
    char name[LW_NAME_MAX];
    char path[128];
    pid_t pid;
    unsigned spawns;
} lw_launch_t;

typedef struct {
    char name[LW_NAME_MAX];
    pid_t pid;
    int scoid;
    int launch;            /* index into launch table, -1 if not launched by us */
    bool connected;
    bool restart_pending;
    bool degraded;
} lw_slot_t;

typedef struct {
    pthread_mutex_t lock;  /* guards everything below; QNX mutexes inherit priority */
    lw_sup_t core;
    lw_slot_t slot[LW_MAX_TASKS];
    lw_launch_t launch[LW_MAX_LAUNCH];
    unsigned n_launch;
    lw_event_t recent[LW_RECENT];
    uint64_t recent_total;
    uint64_t rejected_pulses;
    bool watchdog_withheld;
    lw_ns_t start_ns;
    uint32_t policy_id;        /* 0 when no security policy is loaded */
    char secpol_type[48];      /* our security type after transition, or "-" */
    uint64_t denied_registrations;
    int last_incident;         /* last black-box incident number, 0 if none */
} lw_server_t;

extern lw_server_t g_srv;

lw_ns_t lw_now(void);
const char *lw_kind_name(lw_kind_t k);
const char *lw_action_name(lw_action_t a);
/* Renders the status text. Caller must hold g_srv.lock. */
size_t lw_status_render(char *buf, size_t cap);
/* Attaches the status path and starts its thread. Returns 0 or -1. */
int lw_status_start(const char *path);

#endif
