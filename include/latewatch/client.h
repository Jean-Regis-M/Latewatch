/* SPDX-License-Identifier: MIT */
/* Client library for tasks supervised by latewatchd. */
#ifndef LATEWATCH_CLIENT_H
#define LATEWATCH_CLIENT_H

#include <stdint.h>

#include "lw_core.h"

typedef struct {
    int coid;     /* connection to latewatchd, -1 when closed */
    int prio;     /* priority the pulses are sent at */
    uint8_t task; /* id assigned by latewatchd */
} lw_client_t;

/* Connect and register. Returns 0, or -1 with errno set. */
int lw_client_register(lw_client_t *c, const char *name, const lw_task_config_t *cfg);
/* Non-blocking reports. Return 0, or -1 with errno set. */
int lw_client_checkpoint(const lw_client_t *c, uint8_t cp);
int lw_client_alive(const lw_client_t *c);
void lw_client_close(lw_client_t *c);

#endif
