# Architecture

## Processes and security types

| Process | Type (secure image) | Priority | Responsibility |
|---|---|---|---|
| `latewatchd` | `latewatchd_t`, then `latewatchd_run_t` | SCHED_FIFO 40 | Owns the supervision core; serves registrations and pulses; runs the 1 ms tick; escalates; launches and restarts tasks; publishes `/dev/latewatch/status`. |
| `lw_demo` (any supervised task) | `demo_plant_t` | SCHED_FIFO 20 | Reports checkpoints and alive pulses through the client library. |
| `lw_blackbox` | `lw_blackbox_t` | 10 | Keeps a ring-mode kernel trace; freezes and analyses it on request. |
| `lw_top` | caller's | caller's | Read-only view of the status file and the latest incident. |

## Supervision model (src/core)

A task is a set of checkpoints and permitted transitions `from -> to` with a
time limit (`0` = unbounded). The core is pure C with no allocation or OS
calls; time is passed in by the caller, so the logic is unit tested on QNX
and could run anywhere.

- **Checkpoint report** for a transition that does not exist: sequence error;
  the task is resynchronised so one slip counts once.
- **Report later than the limit**: deadline miss.
- **Tick** (every 1 ms): if every transition out of the current checkpoint is
  bounded and the largest bound has passed, deadline miss (raised once per
  overrun; a later report is not charged again). If the alive window lapses,
  alive miss.
- **Strikes** increase per violation and map to an action:
  `log < degrade_after <= restart_after <= withhold_after`. They survive a
  restart and clear after `recover_after` consecutive clean transitions.
- **Stop** (`lw_task_stop`) pauses supervision while a task is being restarted.
- Events go to a 64-entry ring; overflow drops the oldest and is counted.

## latewatchd (src/server)

- **Channel**: `name_attach("latewatch")`. `MsgReceive` handles the
  `_IO_CONNECT` handshake from `name_open`, rejects other `_IO_*` messages, and
  accepts `LW_MSG_REGISTER`.
- **Registration** is checked with `secpol_check_permission` against the
  custom permission `latewatch:register` (object type: the daemon's own type).
  The check fails closed: if the permission cannot be prepared the daemon does
  not start.
- **Reports** are pulses. The kernel fills each pulse's `scoid`; a report is
  accepted only if that connection registered the task.
- **Tick**: `timer_create` with a `SIGEV_PULSE_INIT` event on a side-channel
  connection to the daemon's own channel.
- **Actions**: degrade sends `SIGUSR1`; restart stops supervision for the task,
  sends `SIGKILL`, and the reaper respawns it with `posix_spawn` under the
  derived type `task`; withhold sets the watchdog-withheld state.
- **Black box**: on a violation (at most one every 2 s) the daemon sends an
  incident message to `latewatch-blackbox`, bounded by `TimerTimeout` on both
  the send and reply phases (20 ms), so a stuck recorder can never stall
  supervision.
- **Privilege drop**: after initialisation `secpol_transition_type(NULL, NULL, 0)`
  moves the daemon to `latewatchd_run_t`.
- **Shutdown**: `SIGTERM`/`SIGINT` stop every task the daemon launched.
- **Locking**: one mutex guards the core and slot state between the
  supervision thread and the resource-manager thread. QNX mutexes use priority
  inheritance, so the low-priority status reader cannot hold up the
  supervisor indefinitely.

## lw_blackbox (src/blackbox)

1. `tracelog_acquire`, then a libtracelog instance in ring mode with 64
   buffers, writing through a callback to `ring.kev`. Kernel classes: thread
   and process only, wide mode (each thread event carries pid, tid, priority
   and policy).
2. On `LW_MSG_INCIDENT` it replies at once, lowers its priority to 10 (the
   receive raised it to the sender's), stops the ring, which flushes the
   history to disk, renames it `incident-NNN.kev`, and restarts recording.
3. Analysis (libtraceparser, two passes): pass 1 finds the end of the trace
   and collects process names from `PROCCREATE_NAME` events; pass 2 sweeps
   thread events, tracking which thread runs on each CPU and the task's state,
   over the last `observed` milliseconds:
   - task RUNNING at least 60% of the window: **SELF OVERRUN**;
   - task READY at least 30%: **INTERFERENCE**, crediting each interval to the
     threads running on the CPUs at the time;
   - one blocked state at least 50%: **BLOCKED** in that state;
   - otherwise **MIXED**.

The event decoding was checked against `traceprinter` on the same trace file
(timestamps, pid, tid, priority and policy match).

## Wire protocol (include/latewatch)

| Message | Direction | Transport |
|---|---|---|
| `LW_MSG_REGISTER` (name, task config) | task to latewatchd | `MsgSend`, reply carries task id |
| `LW_PULSE_CHECKPOINT` (task, cp) | task to latewatchd | `MsgSendPulse` |
| `LW_PULSE_ALIVE` (task) | task to latewatchd | `MsgSendPulse` |
| `LW_MSG_INCIDENT` (violation details) | latewatchd to lw_blackbox | `MsgSend` with `TimerTimeout` |
