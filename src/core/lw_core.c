/* SPDX-License-Identifier: MIT */
#include "lw_core.h"

#include <string.h>

void lw_init(lw_sup_t *s)
{
    memset(s, 0, sizeof(*s));
}

static bool time_ok(lw_sup_t *s, lw_ns_t now)
{
    if (now < s->last_now) {
        return false;
    }
    s->last_now = now;
    return true;
}

static lw_action_t action_for(const lw_task_config_t *c, uint8_t strikes)
{
    if (strikes >= c->withhold_after) {
        return LW_ACT_WITHHOLD;
    }
    if (strikes >= c->restart_after) {
        return LW_ACT_RESTART;
    }
    if (strikes >= c->degrade_after) {
        return LW_ACT_DEGRADE;
    }
    return LW_ACT_LOG;
}

static void raise_violation(lw_sup_t *s, uint8_t id, lw_kind_t kind, uint8_t to,
                            lw_ns_t now, lw_ns_t observed, lw_ns_t limit)
{
    lw_task_t *t = &s->tasks[id];
    lw_event_t *e = &s->ring[s->events_total % LW_EVENT_RING];

    if (t->strikes < UINT8_MAX) {
        t->strikes++;
    }
    t->clean = 0;

    e->time_ns = now;
    e->observed_ns = observed;
    e->limit_ns = limit;
    e->task = id;
    e->from = t->cp;
    e->to = to;
    e->strikes = t->strikes;
    e->kind = kind;
    e->action = action_for(&t->cfg, t->strikes);

    if (e->action == LW_ACT_WITHHOLD) {
        s->withhold_latched = true;
    }
    s->events_total++;
}

static bool config_valid(const lw_task_config_t *c)
{
    if (c->n_transitions > LW_MAX_TRANSITIONS || c->recover_after == 0 ||
        c->degrade_after == 0 || c->degrade_after > c->restart_after ||
        c->restart_after > c->withhold_after) {
        return false;
    }
    /* Reject duplicates: one move must have exactly one limit. */
    for (uint8_t i = 0; i < c->n_transitions; i++) {
        for (uint8_t j = (uint8_t)(i + 1u); j < c->n_transitions; j++) {
            if (c->transitions[i].from == c->transitions[j].from &&
                c->transitions[i].to == c->transitions[j].to) {
                return false;
            }
        }
    }
    return true;
}

lw_status_t lw_add_task(lw_sup_t *s, const lw_task_config_t *cfg, uint8_t *id_out)
{
    if (s == NULL || cfg == NULL || id_out == NULL || !config_valid(cfg)) {
        return LW_ERR_INVALID;
    }
    if (s->n_tasks >= LW_MAX_TASKS) {
        return LW_ERR_FULL;
    }
    memset(&s->tasks[s->n_tasks], 0, sizeof(s->tasks[0]));
    s->tasks[s->n_tasks].cfg = *cfg;
    *id_out = s->n_tasks++;
    return LW_OK;
}

static void arm(lw_task_t *t, lw_ns_t now)
{
    t->started = true;
    t->cp = t->cfg.initial_cp;
    t->cp_time = now;
    t->overdue_reported = false;
    t->clean = 0;
    t->alive_due = now + t->cfg.alive_period_ns + t->cfg.alive_tolerance_ns;
}

lw_status_t lw_task_start(lw_sup_t *s, uint8_t id, lw_ns_t now)
{
    if (s == NULL || id >= s->n_tasks) {
        return LW_ERR_INVALID;
    }
    if (!time_ok(s, now)) {
        return LW_ERR_TIME;
    }
    arm(&s->tasks[id], now);
    return LW_OK;
}

lw_status_t lw_task_restarted(lw_sup_t *s, uint8_t id, lw_ns_t now)
{
    lw_status_t st = lw_task_start(s, id, now);

    if (st == LW_OK) {
        s->tasks[id].restarts++;
    }
    return st;
}

lw_status_t lw_task_stop(lw_sup_t *s, uint8_t id)
{
    if (s == NULL || id >= s->n_tasks) {
        return LW_ERR_INVALID;
    }
    s->tasks[id].started = false;
    return LW_OK;
}

static lw_status_t check_report(lw_sup_t *s, uint8_t id, lw_ns_t now)
{
    if (s == NULL || id >= s->n_tasks) {
        return LW_ERR_INVALID;
    }
    if (!time_ok(s, now)) {
        return LW_ERR_TIME;
    }
    return s->tasks[id].started ? LW_OK : LW_ERR_STATE;
}

lw_status_t lw_alive(lw_sup_t *s, uint8_t id, lw_ns_t now)
{
    lw_status_t st = check_report(s, id, now);

    if (st != LW_OK) {
        return st;
    }
    s->tasks[id].alive_due =
        now + s->tasks[id].cfg.alive_period_ns + s->tasks[id].cfg.alive_tolerance_ns;
    return LW_OK;
}

static const lw_transition_t *find_move(const lw_task_config_t *c, uint8_t from, uint8_t to)
{
    for (uint8_t i = 0; i < c->n_transitions; i++) {
        if (c->transitions[i].from == from && c->transitions[i].to == to) {
            return &c->transitions[i];
        }
    }
    return NULL;
}

static void move_to(lw_task_t *t, uint8_t cp, lw_ns_t now)
{
    t->cp = cp;
    t->cp_time = now;
    t->overdue_reported = false;
}

lw_status_t lw_checkpoint(lw_sup_t *s, uint8_t id, uint8_t cp, lw_ns_t now)
{
    lw_status_t st = check_report(s, id, now);

    if (st != LW_OK) {
        return st;
    }

    lw_task_t *t = &s->tasks[id];
    const lw_transition_t *m = find_move(&t->cfg, t->cp, cp);
    lw_ns_t elapsed = now - t->cp_time;

    if (m == NULL) {
        raise_violation(s, id, LW_SEQUENCE_ERROR, cp, now, elapsed, 0);
        move_to(t, cp, now); /* resynchronise so one slip is one violation */
        return LW_VIOLATION;
    }

    if (t->overdue_reported) {
        /* lw_tick already charged this overrun; do not charge it twice. */
        move_to(t, cp, now);
        return LW_VIOLATION;
    }

    if (m->max_ns != 0 && elapsed > m->max_ns) {
        raise_violation(s, id, LW_DEADLINE_MISSED, cp, now, elapsed, m->max_ns);
        move_to(t, cp, now);
        return LW_VIOLATION;
    }

    move_to(t, cp, now);
    if (t->strikes > 0 && !s->withhold_latched) {
        if (++t->clean >= t->cfg.recover_after) {
            t->strikes = 0;
            t->clean = 0;
        }
    }
    return LW_OK;
}

/* Latest time any outgoing move may still legally complete; 0 if unbounded. */
static lw_ns_t overdue_limit(const lw_task_t *t)
{
    lw_ns_t limit = 0;
    bool any = false;

    for (uint8_t i = 0; i < t->cfg.n_transitions; i++) {
        const lw_transition_t *m = &t->cfg.transitions[i];

        if (m->from != t->cp) {
            continue;
        }
        if (m->max_ns == 0) {
            return 0;
        }
        any = true;
        if (m->max_ns > limit) {
            limit = m->max_ns;
        }
    }
    return any ? limit : 0;
}

int lw_tick(lw_sup_t *s, lw_ns_t now)
{
    int raised = 0;

    if (s == NULL || !time_ok(s, now)) {
        return -1;
    }

    for (uint8_t id = 0; id < s->n_tasks; id++) {
        lw_task_t *t = &s->tasks[id];

        if (!t->started) {
            continue;
        }

        if (t->cfg.alive_period_ns != 0 && now > t->alive_due) {
            lw_ns_t alive_limit = t->cfg.alive_period_ns + t->cfg.alive_tolerance_ns;

            raise_violation(s, id, LW_ALIVE_MISSED, t->cp, now,
                            now - t->alive_due + alive_limit, alive_limit);
            t->alive_due = now + t->cfg.alive_period_ns;
            raised++;
        }

        lw_ns_t limit = overdue_limit(t);

        if (limit != 0 && !t->overdue_reported && now - t->cp_time > limit) {
            raise_violation(s, id, LW_DEADLINE_MISSED, t->cp, now, now - t->cp_time, limit);
            t->overdue_reported = true;
            raised++;
        }
    }
    return raised;
}

bool lw_watchdog_ok(const lw_sup_t *s)
{
    return s != NULL && !s->withhold_latched;
}

bool lw_next_event(lw_sup_t *s, lw_event_t *out)
{
    if (s == NULL || out == NULL) {
        return false;
    }
    if (s->events_total - s->events_read > LW_EVENT_RING) {
        uint64_t oldest = s->events_total - LW_EVENT_RING;

        s->events_dropped += oldest - s->events_read;
        s->events_read = oldest;
    }
    if (s->events_read == s->events_total) {
        return false;
    }
    *out = s->ring[s->events_read % LW_EVENT_RING];
    s->events_read++;
    return true;
}
