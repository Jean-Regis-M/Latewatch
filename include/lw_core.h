/* SPDX-License-Identifier: MIT */
/*
 * latewatch supervision core.
 *
 * Portable and OS-free: no allocation, no clocks, no I/O. Callers pass
 * monotonic time in nanoseconds and act on the returned decisions, so the
 * logic can be unit-tested on any host. QNX integration lives elsewhere.
 * Not thread-safe: one thread must own an lw_sup_t.
 */
#ifndef LW_CORE_H
#define LW_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define LW_MAX_TASKS 16u
#define LW_MAX_TRANSITIONS 16u
#define LW_EVENT_RING 64u

typedef uint64_t lw_ns_t;

typedef enum {
    LW_OK = 0,
    LW_ERR_INVALID,   /* bad argument or configuration */
    LW_ERR_FULL,      /* no task slot left */
    LW_ERR_STATE,     /* task not started */
    LW_ERR_TIME,      /* time went backwards */
    LW_VIOLATION      /* report accepted, and it was a violation */
} lw_status_t;

typedef enum { LW_ALIVE_MISSED, LW_DEADLINE_MISSED, LW_SEQUENCE_ERROR } lw_kind_t;

typedef enum { LW_ACT_LOG, LW_ACT_DEGRADE, LW_ACT_RESTART, LW_ACT_WITHHOLD } lw_action_t;

/* A permitted move between checkpoints. max_ns == 0 means no time limit. */
typedef struct {
    uint8_t from;
    uint8_t to;
    lw_ns_t max_ns;
} lw_transition_t;

typedef struct {
    lw_ns_t alive_period_ns;    /* 0 disables alive supervision */
    lw_ns_t alive_tolerance_ns;
    uint8_t initial_cp;
    uint8_t n_transitions;
    lw_transition_t transitions[LW_MAX_TRANSITIONS];
    /* Strike counts at which each action starts: 1 <= degrade <= restart <= withhold. */
    uint8_t degrade_after;
    uint8_t restart_after;
    uint8_t withhold_after;
    uint16_t recover_after;     /* consecutive clean transitions that clear strikes; >= 1 */
} lw_task_config_t;

typedef struct {
    lw_ns_t time_ns;
    lw_ns_t observed_ns;
    lw_ns_t limit_ns;
    uint8_t task;
    uint8_t from;
    uint8_t to;
    uint8_t strikes;
    lw_kind_t kind;
    lw_action_t action;
} lw_event_t;

typedef struct {
    lw_task_config_t cfg;
    lw_ns_t cp_time;
    lw_ns_t alive_due;
    uint32_t restarts;
    uint8_t cp;
    uint8_t strikes;
    uint16_t clean;
    bool started;
    bool overdue_reported;
} lw_task_t;

typedef struct {
    lw_task_t tasks[LW_MAX_TASKS];
    lw_event_t ring[LW_EVENT_RING];
    uint64_t events_total;
    uint64_t events_read;
    uint64_t events_dropped;
    lw_ns_t last_now;
    uint8_t n_tasks;
    bool withhold_latched;
} lw_sup_t;

void lw_init(lw_sup_t *s);
lw_status_t lw_add_task(lw_sup_t *s, const lw_task_config_t *cfg, uint8_t *id_out);
lw_status_t lw_task_start(lw_sup_t *s, uint8_t id, lw_ns_t now);
/* Call after the host has restarted a task. Strikes persist, so a task that
 * keeps failing after restarts still reaches the withhold action. */
lw_status_t lw_task_restarted(lw_sup_t *s, uint8_t id, lw_ns_t now);
/* Suspend supervision, e.g. while the host restarts the task. Reports are
 * rejected with LW_ERR_STATE until lw_task_start or lw_task_restarted. */
lw_status_t lw_task_stop(lw_sup_t *s, uint8_t id);
lw_status_t lw_alive(lw_sup_t *s, uint8_t id, lw_ns_t now);
lw_status_t lw_checkpoint(lw_sup_t *s, uint8_t id, uint8_t cp, lw_ns_t now);
/* Detects silent failures. Returns violations raised, or -1 if time regressed. */
int lw_tick(lw_sup_t *s, lw_ns_t now);
/* False once any task has reached the withhold action. Latched until lw_init. */
bool lw_watchdog_ok(const lw_sup_t *s);
/* Oldest-first. Returns false when no unread event remains. */
bool lw_next_event(lw_sup_t *s, lw_event_t *out);

#endif
