# latewatch

![latewatch: catch it late, know why](assets/thumbnail.png)

**Deadline supervision and a timing-fault black box for QNX 8.0.**

`QNX SDP 8.0` · `C11` · `33/33 system checks with the security policy enforced` · `0 compiler warnings (-Werror)` · `MIT`

latewatch catches the failure that process monitors miss: a task that is still
alive, but **late or out of order**. It escalates in steps (log, degrade,
restart, withhold the hardware watchdog), and when something is late it
freezes a kernel trace of the moments before the fault and states **why**:
the task overran its own computation, another thread held the CPU (named, with
its priority), or the task was blocked (and in which kernel state).

It is written in C directly on QNX's native interfaces: message passing,
pulses, timers, a resource manager, kernel event tracing and security
policies. No middleware, no Linux compatibility layer.

## At a glance

| | |
|---|---|
| **Detects** | late steps, silent tasks (within 1 ms of the limit), skipped or out-of-order steps |
| **Responds** | log, degrade, restart (strikes kept), withhold the watchdog |
| **Explains** | SELF OVERRUN, INTERFERENCE (which threads, which priority), BLOCKED (which state), from a frozen kernel trace |
| **Protects** | reports accepted only from the registering connection; custom policy permission `latewatch:register`; privilege drop after start-up |
| **Proven on** | QNX 8.0 (x86_64, QEMU/KVM): unit 13/13, scenario 31/31 without a policy, 33/33 with the policy enforced in consecutive runs |

## For judges: where the QNX work is

| QNX technology | File | What to look at |
|---|---|---|
| Native message passing and pulses | [src/server/latewatchd.c](src/server/latewatchd.c) | `name_attach`, the `MsgReceive` loop, `owns()` checking the kernel `scoid` of every pulse |
| Timers as pulses | [src/server/latewatchd.c](src/server/latewatchd.c) | `start_tick_timer`: `timer_create` + `SIGEV_PULSE_INIT` |
| Bounded IPC | [src/server/latewatchd.c](src/server/latewatchd.c) | `blackbox_notify`: `TimerTimeout` on send and reply |
| Resource manager | [src/server/status.c](src/server/status.c) | `/dev/latewatch/status` via `secpol_resmgr_attach`, `iofunc_read_verify` |
| Security policies | [src/server/latewatchd.c](src/server/latewatchd.c), [policy/qemu-x86_64.secpol](policy/qemu-x86_64.secpol) | custom permission, `secpol_transition_type`, typed `posix_spawn` |
| Kernel event tracing | [src/blackbox/lw_blackbox.c](src/blackbox/lw_blackbox.c) | `tracelog_*` ring mode, `TraceEvent` class selection, `traceparser_*` analysis |
| Real-time scheduling | everywhere | `SCHED_FIFO` priorities 40 / 20 / 10; explicit priority drop after an inherited-priority receive |

**Verify it yourself** (QNX SDP 8.0 environment loaded, Linux or WSL2 host with QEMU):

```bash
make
mkqnximage --type=qemu --arch=x86_64 --secpol=secure --policy=$PWD/policy/qemu-x86_64.secpol \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub --noprompt      # run inside an empty directory
scripts/qemu.sh start <that_directory> 2224
scripts/qemu.sh test  <that_directory> 2224 secure                # expect: 33 passed, 0 failed
```

![lw_top showing the black box diagnosing CPU interference](assets/screenshots/top_interference.png)

*Above: `lw_top` on QNX 8.0 with the security policy enforced. A priority-30
CPU hog starved the supervised control loop; latewatchd (priority 40) detected
the missed deadline, and the black box named the thread that held the CPUs.
Image rendered from terminal output captured on the target
(`assets/captures/top_interference.ansi`).*

---

## The problem

QNX's `ham` and `wdtkick` handle process death and system liveness. A control
task that is alive but late, or skips a step, is not caught by either, and the
Adaptive Partitioning scheduler (APS) used for CPU budgets in earlier releases
is not part of QNX 8.0. When a deadline is missed in the field, engineers are
usually left asking what the CPU was doing at that moment, and the evidence is
gone.

## What latewatch does

| Capability | How |
|---|---|
| **Deadline, alive and sequence supervision** | Tasks report checkpoints as non-blocking QNX pulses. Each permitted transition has a time limit; a 1 ms timer pulse detects silent tasks as soon as a limit passes. |
| **Escalation ladder** | Strikes accumulate per task: log, degrade (signal to the task), restart (kill and respawn), then withhold the watchdog. Strikes persist across restarts and clear after a configurable clean run. |
| **Timing-fault black box** | `lw_blackbox` keeps the kernel tracer running in a memory ring (libtracelog). On a violation the ring is saved and analysed (libtraceparser): **SELF OVERRUN**, **INTERFERENCE** (with the threads and priorities that held the CPUs) or **BLOCKED** (and in which state). |
| **Least-privilege security policy** | Each component runs under its own QNX security type. Only supervised tasks hold the custom permission `latewatch:register`; latewatchd drops to a reduced type after start-up. |
| **Live state in the filesystem** | A resource manager publishes `/dev/latewatch/status`; `lw_top` shows it with the latest verdict. |
| **Forgery resistance** | Reports are accepted only from the connection that registered the task (kernel-supplied `scoid`). |

## Why QNX 8.0

latewatch depends on things QNX provides as part of the OS design:

- **Priority-preemptive scheduling.** The supervisor runs above the tasks it
  watches, so a misbehaving task cannot stop its own detection. The test suite
  shows this: a priority-30 hog starves the plant, and latewatchd at priority
  40 still detects it and freezes the trace.
- **Native message passing with priority inheritance.** Checkpoints are pulses
  that never block the task; registration is a synchronous message. Because a
  QNX server inherits its client's priority, `lw_blackbox` explicitly drops its
  priority after replying so its analysis never competes with the plant.
- **Microkernel process isolation.** The supervisor, the recorder and each task
  are separate processes; a task crash or restart cannot corrupt supervisor
  state.
- **Kernel event tracing** with per-event CPU, thread state and priority, which
  makes the black box's diagnosis possible.
- **Security policies** (`secpol`) to enforce who may register and to strip the
  supervisor's privileges after initialisation.

## Architecture

```
            pulses (checkpoint, alive)             MsgSend (incident, 20 ms timeout)
 lw_demo ------------------------------> latewatchd ---------------------------> lw_blackbox
 demo_plant_t   MsgSend (register)     latewatchd_run_t                          lw_blackbox_t
     ^                                   |    |   \                                  |
     |  SIGUSR1 degrade / SIGKILL restart|    |    \ resource manager                | libtracelog ring
     +-----------------------------------+    |     -> /dev/latewatch/status         | libtraceparser
                                              |                                      v
                                   1 ms timer pulse                  /tmp/latewatch/incident-NNN.{kev,txt}
```

| Component | Role |
|---|---|
| `src/core/` | Portable supervision core: no allocation, no clocks, no OS calls. Unit tested. |
| `src/server/latewatchd.c` | QNX server: `name_attach` channel, pulses, timer, escalation, restarts, secpol. |
| `src/server/status.c` | Resource manager for `/dev/latewatch/status` (`secpol_resmgr_attach`). |
| `src/client/` | Client library: `lw_client_register`, `lw_client_checkpoint`, `lw_client_alive`. |
| `src/blackbox/` | Ring-mode kernel trace recorder and analyser. |
| `src/demo/` | `lw_demo` (10 ms control loop with injectable faults), `lw_rogue` (forger, hog, unauthorised client), `lw_top`. |
| `policy/` | Reviewed security policy for the QEMU image. |
| `tools/` | `curate_policy.py` (secpolgenerate output to reviewed policy), `ansi2png.py`. |

More detail: [docs/architecture.md](docs/architecture.md).

## Build

Requirements: QNX SDP 8.0 (free non-commercial licence via
[QNX Everywhere](https://www.qnx.com/getqnx)) on a Windows or Linux host.

```bash
# Linux host:  source ~/qnx800/qnxsdp-env.sh
# Windows host: run qnxsdp-env.bat, then use the same command
make            # builds for aarch64le (Raspberry Pi 5) and x86_64 (QEMU)
```

Toolchain used for the results below: QNX SDP 8.0 (installed packages up to
GA 8.0.6), `qcc` with GCC 12.2.0, targets `gcc_ntoaarch64le` and
`gcc_ntox86_64`. Every file builds with
`-Wall -Wextra -Werror -Wconversion -Wshadow`.

## Run

On the QNX target, as root:

```sh
lw_blackbox -d /tmp/latewatch &                          # optional recorder
latewatchd -s demo-plant=/path/to/lw_demo &              # supervisor, launches the demo
lw_top                                                   # live view
kill -s USR2 <demo pid>    # inject a compute overrun
lw_rogue hog 150 30        # starve the demo with a priority-30 hog
kill -s TTIN <demo pid>    # 300 ms stall
```

With the security policy loaded, start the daemons under their types:
`on -T lw_blackbox_t lw_blackbox ...` and `on -T latewatchd_t latewatchd ...`.

Supervising your own task:

```c
lw_task_config_t cfg = { .alive_period_ns = 100000000, .alive_tolerance_ns = 20000000,
                         .initial_cp = 2, .n_transitions = 3,
                         .degrade_after = 3, .restart_after = 6, .withhold_after = 12,
                         .recover_after = 600 };
cfg.transitions[0] = (lw_transition_t){ 2, 0, 30000000 };  /* actuate -> sense, 30 ms */
cfg.transitions[1] = (lw_transition_t){ 0, 1,  5000000 };  /* sense -> compute, 5 ms */
cfg.transitions[2] = (lw_transition_t){ 1, 2,  8000000 };  /* compute -> actuate, 8 ms */
lw_client_t c;
lw_client_register(&c, "my-task", &cfg);
for (;;) { lw_client_checkpoint(&c, 0); /* ... */ lw_client_checkpoint(&c, 1); /* ... */ }
```

## Test

Target and environment for the recorded results: **QNX SDP 8.0, x86_64,
QEMU 8.2.2 with KVM, in WSL2 Ubuntu 24.04 on a Windows 11 host**, images built
with `mkqnximage`.

```bash
scripts/qemu.sh start <image_dir> 2224
scripts/qemu.sh test  <image_dir> 2224 secure     # or: none
```

| Suite | Result | Log |
|---|---|---|
| Unit tests (`tests/unit`), on QNX | 13/13 pass | [tests/results/unit_core_qemu_x86_64.txt](tests/results/unit_core_qemu_x86_64.txt) |
| System scenario, no policy | 31/31 pass | [tests/results/nopolicy_run.txt](tests/results/nopolicy_run.txt) |
| System scenario, secure policy enforced | 33/33 pass, 3 consecutive runs, plus the repo-script run | [tests/results/](tests/results/) |

The scenario (`tests/system/scenario.sh`) checks forged-pulse rejection,
policy denial of an unauthorised registration, stall detection (deadline and
alive), sequence errors, the black-box verdicts (BLOCKED, INTERFERENCE naming
the hog, SELF OVERRUN), every rung of the escalation ladder, strike
persistence across restarts, and clean shutdown with no orphaned tasks.
Details: [docs/testing.md](docs/testing.md).

## Security policy

`policy/qemu-x86_64.secpol` was produced with QNX's own workflow:
`mkqnximage --secpol=develop` while the scenario ran, then
`tools/curate_policy.py` and review, then `--secpol=secure`. Under it, the root
shell can read the status but cannot register as a task, cannot see the
supervised task in `pidin`, and latewatchd runs without `pathspace` after
start-up. See [docs/security.md](docs/security.md).

## Limitations

- **Raspberry Pi 5 not yet verified.** Everything builds for `aarch64le`, but
  all recorded runs are on QEMU x86_64. Hardware watchdog integration (the
  final rung currently sets a flag and logs) and a Pi-specific security policy
  depend on running on the board.
- **Timing figures are not benchmarks.** The milliseconds in logs and images
  describe faults that were deliberately injected, in a VM whose timing is
  affected by the host. No performance claims are made.
- The demo's limits are deliberately wide so only injected faults cross them
  in a VM. Real deployments must set limits from measurements on the target.
- latewatch is a development and diagnosis aid. It is **not** a certified
  safety mechanism and makes no regulatory claims.

## Tutorial

[docs/tutorial-secpol.md](docs/tutorial-secpol.md): *Give a QNX 8.0 service
least privilege with secpolgenerate, a custom permission and a type transition.*

## Licence

MIT, see [LICENSE](LICENSE). The repository contains only original source and
build instructions; it does not include QNX software, images or licence keys.

QNX is a trademark of BlackBerry Limited. latewatch is an independent project
and is not affiliated with or endorsed by BlackBerry.
