/* SPDX-License-Identifier: MIT */
#include "lw_core.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); failures++; } } while (0)
#define MS(x) ((lw_ns_t)(x) * 1000000u)

/* Loop 0 -> 1 (10 ms limit) -> 0 (no limit). */
static uint8_t setup(lw_sup_t *s, lw_ns_t alive)
{
    lw_task_config_t c;
    uint8_t id = 99;

    memset(&c, 0, sizeof(c));
    c.alive_period_ns = alive;
    c.alive_tolerance_ns = MS(1);
    c.n_transitions = 2;
    c.transitions[0] = (lw_transition_t){0, 1, MS(10)};
    c.transitions[1] = (lw_transition_t){1, 0, 0};
    c.degrade_after = 2;
    c.restart_after = 3;
    c.withhold_after = 4;
    c.recover_after = 2;
    lw_init(s);
    CHECK(lw_add_task(s, &c, &id) == LW_OK);
    CHECK(lw_task_start(s, id, 0) == LW_OK);
    return id;
}

static void clean_cycle_has_no_events(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, 0);
    CHECK(lw_checkpoint(&s, id, 1, MS(10)) == LW_OK); /* limit is inclusive */
    CHECK(lw_checkpoint(&s, id, 0, MS(50)) == LW_OK);
    CHECK(lw_tick(&s, MS(55)) == 0);
    CHECK(!lw_next_event(&s, &e));
    CHECK(lw_watchdog_ok(&s));
}

static void late_report_is_deadline_miss(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, 0);
    CHECK(lw_checkpoint(&s, id, 1, MS(11)) == LW_VIOLATION);
    CHECK(lw_next_event(&s, &e));
    CHECK(e.kind == LW_DEADLINE_MISSED && e.observed_ns == MS(11) && e.limit_ns == MS(10));
    CHECK(e.action == LW_ACT_LOG);
}

static void silent_task_caught_once_by_tick(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, 0);
    CHECK(lw_tick(&s, MS(10)) == 0);
    CHECK(lw_tick(&s, MS(11)) == 1);
    CHECK(lw_tick(&s, MS(12)) == 0);
    CHECK(lw_checkpoint(&s, id, 1, MS(20)) == LW_VIOLATION); /* not charged twice */
    CHECK(lw_next_event(&s, &e) && e.kind == LW_DEADLINE_MISSED);
    CHECK(!lw_next_event(&s, &e));
}

static void out_of_order_is_sequence_error(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, 0);
    CHECK(lw_checkpoint(&s, id, 7, MS(1)) == LW_VIOLATION);
    CHECK(lw_next_event(&s, &e) && e.kind == LW_SEQUENCE_ERROR && e.to == 7);
}

static void alive_miss_detected_and_refreshed(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, MS(5));
    CHECK(lw_tick(&s, MS(4)) == 0);
    CHECK(lw_alive(&s, id, MS(4)) == LW_OK);           /* alive due at 10 ms */
    CHECK(lw_checkpoint(&s, id, 1, MS(9)) == LW_OK);   /* leave the 10 ms step */
    CHECK(lw_tick(&s, MS(10)) == 0);
    CHECK(lw_tick(&s, MS(11)) == 1);
    CHECK(lw_next_event(&s, &e) && e.kind == LW_ALIVE_MISSED);
    CHECK(!lw_next_event(&s, &e));
}

/* Found on QNX: one tick can expire an alive window and a step deadline together. */
static void tick_reports_alive_and_deadline_together(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, MS(5));
    CHECK(lw_alive(&s, id, MS(4)) == LW_OK);           /* alive due at 10 ms; step limit 10 ms */
    CHECK(lw_tick(&s, MS(11)) == 2);
    CHECK(lw_next_event(&s, &e) && e.kind == LW_ALIVE_MISSED && e.strikes == 1);
    CHECK(lw_next_event(&s, &e) && e.kind == LW_DEADLINE_MISSED && e.strikes == 2);
    CHECK(e.action == LW_ACT_DEGRADE);
}

static void ladder_escalates_and_latches(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, 0);
    lw_ns_t now = 0;
    const lw_action_t want[4] = {LW_ACT_LOG, LW_ACT_DEGRADE, LW_ACT_RESTART, LW_ACT_WITHHOLD};
    for (int i = 0; i < 4; i++) {
        now += MS(20);
        CHECK(lw_checkpoint(&s, id, 1, now) == LW_VIOLATION);
        now += MS(1);
        CHECK(lw_checkpoint(&s, id, 0, now) == LW_OK);
        CHECK(lw_next_event(&s, &e) && e.action == want[i]);
    }
    CHECK(!lw_watchdog_ok(&s));
}

static void clean_runs_clear_strikes(void)
{
    lw_sup_t s;
    uint8_t id = setup(&s, 0);
    CHECK(lw_checkpoint(&s, id, 1, MS(20)) == LW_VIOLATION);
    CHECK(s.tasks[id].strikes == 1);
    CHECK(lw_checkpoint(&s, id, 0, MS(21)) == LW_OK);
    CHECK(s.tasks[id].strikes == 1);
    CHECK(lw_checkpoint(&s, id, 1, MS(22)) == LW_OK);
    CHECK(s.tasks[id].strikes == 0);
}

static void restart_keeps_strikes(void)
{
    lw_sup_t s;
    uint8_t id = setup(&s, 0);
    CHECK(lw_checkpoint(&s, id, 1, MS(20)) == LW_VIOLATION);
    CHECK(lw_task_restarted(&s, id, MS(30)) == LW_OK);
    CHECK(s.tasks[id].strikes == 1 && s.tasks[id].restarts == 1 && s.tasks[id].cp == 0);
}

static void stopped_task_is_not_supervised(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, MS(5));
    CHECK(lw_task_stop(&s, id) == LW_OK);
    CHECK(lw_tick(&s, MS(100)) == 0);                 /* silent but stopped: no events */
    CHECK(lw_checkpoint(&s, id, 1, MS(101)) == LW_ERR_STATE);
    CHECK(!lw_next_event(&s, &e));
    CHECK(lw_task_restarted(&s, id, MS(102)) == LW_OK);
    CHECK(lw_tick(&s, MS(113)) == 2);                 /* supervision resumed */
    CHECK(lw_task_stop(&s, 99) == LW_ERR_INVALID);
}

static void bad_input_rejected(void)
{
    lw_sup_t s; lw_task_config_t c; uint8_t id;
    uint8_t ok = setup(&s, 0);
    CHECK(lw_checkpoint(&s, 200, 1, MS(1)) == LW_ERR_INVALID);
    CHECK(lw_checkpoint(&s, ok, 1, MS(5)) == LW_OK);
    CHECK(lw_checkpoint(&s, ok, 0, MS(4)) == LW_ERR_TIME);
    CHECK(lw_tick(&s, MS(1)) == -1);
    memset(&c, 0, sizeof(c));
    CHECK(lw_add_task(&s, &c, &id) == LW_ERR_INVALID); /* zero thresholds */
    c.degrade_after = 3; c.restart_after = 2; c.withhold_after = 4; c.recover_after = 1;
    CHECK(lw_add_task(&s, &c, &id) == LW_ERR_INVALID); /* out of order */
    c.degrade_after = 1; c.restart_after = 2; c.n_transitions = LW_MAX_TRANSITIONS + 1;
    CHECK(lw_add_task(&s, &c, &id) == LW_ERR_INVALID);
    c.n_transitions = 2;
    c.transitions[0] = (lw_transition_t){0, 1, 1};
    c.transitions[1] = (lw_transition_t){0, 1, 2};
    CHECK(lw_add_task(&s, &c, &id) == LW_ERR_INVALID); /* duplicate move */
}

static void not_started_rejected(void)
{
    lw_sup_t s; lw_task_config_t c; uint8_t id;
    memset(&c, 0, sizeof(c));
    c.degrade_after = c.restart_after = c.withhold_after = 1;
    c.recover_after = 1;
    lw_init(&s);
    CHECK(lw_add_task(&s, &c, &id) == LW_OK);
    CHECK(lw_alive(&s, id, 1) == LW_ERR_STATE);
    CHECK(lw_checkpoint(&s, id, 0, 1) == LW_ERR_STATE);
}

static void ring_overwrites_oldest_and_counts(void)
{
    lw_sup_t s; lw_event_t e;
    uint8_t id = setup(&s, 0);
    unsigned n = 0;
    for (unsigned i = 1; i <= LW_EVENT_RING + 5u; i++) {
        CHECK(lw_checkpoint(&s, id, 7, MS(i)) == LW_VIOLATION);
    }
    CHECK(lw_next_event(&s, &e) && e.time_ns == MS(6));
    n = 1;
    while (lw_next_event(&s, &e)) { n++; }
    CHECK(n == LW_EVENT_RING && s.events_dropped == 5);
}

int main(void)
{
    clean_cycle_has_no_events();
    late_report_is_deadline_miss();
    silent_task_caught_once_by_tick();
    out_of_order_is_sequence_error();
    alive_miss_detected_and_refreshed();
    tick_reports_alive_and_deadline_together();
    ladder_escalates_and_latches();
    clean_runs_clear_strikes();
    restart_keeps_strikes();
    stopped_task_is_not_supervised();
    bad_input_rejected();
    not_started_rejected();
    ring_overwrites_oldest_and_counts();
    if (failures) {
        printf("FAILED: %d\n", failures);
        return 1;
    }
    printf("ALL PASSED\n");
    return 0;
}
