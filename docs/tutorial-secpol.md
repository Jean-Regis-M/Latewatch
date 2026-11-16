# Least privilege for a QNX 8.0 service with secpolgenerate

*A hands-on tutorial: give a native QNX server its own security type, a custom
permission that controls who may use it, and a privilege drop after start-up,
then prove the policy is enforced. About 60 minutes.*

## What you will learn

- How QNX 8.0 security policies are produced from observed behaviour with
  `secpolgenerate`, instead of being written from scratch.
- How a server checks a **custom permission** (`secpol_get_permission`,
  `secpol_check_permission`).
- How a server **drops privilege** after initialisation
  (`secpol_transition_type`) and starts children under a **derived type**
  (`secpol_posix_spawnattr_settypeid`).
- How to verify enforcement: an unauthorised client gets `EPERM`.

The example is the latewatch supervisor from this repository, but each step
applies to any resource manager or `name_attach` server.

## Prerequisites

- QNX SDP 8.0 with a non-commercial licence ([QNX Everywhere](https://www.qnx.com/getqnx)),
  including the packages *Security - Security Policy - Core / Support / Tools*
  (installed with SDP 8.0 by default).
- A Linux host or WSL2 with `qemu-system-x86_64` (`sudo apt install qemu-system-x86`).
- An SSH key pair; this tutorial uses `~/.ssh/id_ed25519`.
- This repository, built with `make` in an SDP environment shell.

## Step 1: make the code policy-aware

These calls are no-ops when no policy is loaded, so the same binary runs on
any image. From `src/server/latewatchd.c`:

```c
#include <secpol/secpol.h>            /* link with -lsecpol */

/* Open the policy once while privileged; later NULL-handle calls use it. */
secpol_open(NULL, SECPOL_USE_AS_DEFAULT);

/* A custom permission: class "latewatch", permission "register". */
secpol_permission_t *perm = secpol_get_permission(NULL, "latewatch", "register", 0);
if (perm == NULL) { perror("secpol_get_permission"); return 1; }   /* fail closed */

/* In the MsgReceive loop, for each registration message: */
if (secpol_check_permission(&info, secpol_type_id(), perm) == -1) {
    MsgError(rcvid, EPERM);            /* caller's type lacks latewatch:register */
}

/* Children start under the type derived from ours with the name "task". */
secpol_posix_spawnattr_settypeid(NULL, &attr, "task", 0);

/* After initialisation, drop to the type derived with the name "run". */
if (secpol_transition_type(NULL, NULL, 0) == 0) {
    /* now running with only the run-time privileges */
}
```

Without a policy, `secpol_check_permission` allows root callers only, and
`secpol_transition_type` fails with `ENOTSUP`, which you should treat as
"carry on".

## Step 2: build a policy-generating image

```bash
mkdir ~/qnxvm-dev && cd ~/qnxvm-dev
mkqnximage --type=qemu --arch=x86_64 --secpol=develop \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub --noprompt
```

In `develop` mode the image starts `secpolgenerate`, which records every
privileged operation and creates types on demand. The installed `mkqnximage`
accepts `no|develop|open|secure`; check yours with `mkqnximage --help=secpol`.

Boot it (this repository's script uses QEMU user networking with port 2223
forwarded to SSH):

```bash
scripts/qemu.sh start ~/qnxvm-dev 2223
```

Expected: `QNX up after 6 s` (time varies).

## Step 3: exercise every code path under its type

Copy the binaries and run the scenario, starting the daemons with `on -T`:

```bash
scripts/qemu.sh shell ~/qnxvm-dev 2223
# on the target:
on -T lw_blackbox_t /tmp/lw/lw_blackbox -d /tmp/latewatch &
on -T latewatchd_t  /tmp/lw/latewatchd -s demo-plant=/tmp/lw/lw_demo &
```

The repository's `scripts/qemu.sh test <dir> <port>` copies the binaries and
runs `tests/system/scenario.sh`, which exercises registration, restarts and
every other privileged path. In the status file you should see the
transition generated on the fly:

```
security policy 1  type latewatchd_t__run  ...
```

## Step 4: fetch and curate the generated policy

```bash
ssh -p 2223 root@127.0.0.1 cat /dev/secpolgenerate/policy > generated.txt
```

The generator names types after their origin (`latewatchd_t__run`,
`latewatchd_t__run__task`) and even records the custom class:

```
class latewatch {
    register
};
allow latewatchd_t__run__task latewatchd_t__run:latewatch {
    register
};
```

Rename the generated types to readable names and add the review header:

```bash
python3 tools/curate_policy.py generated.txt my.secpol "my QEMU image"
```

Read the result. For each latewatch type, check that every ability is one you
expect. For example `latewatchd_run_t` should keep only `spawn` and
`settypeid:demo_plant_t`, and must not have `pathspace`. Then compile:

```bash
secpolcompile -o secpol.bin my.secpol
```

Errors name the line, for example `undefined type 'demo_plant_t'`.

## Step 5: build and boot the secure image

```bash
mkdir ~/qnxvm-secure && cd ~/qnxvm-secure
mkqnximage --type=qemu --arch=x86_64 --secpol=secure --policy=$PWD/../my.secpol \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub --noprompt
scripts/qemu.sh start ~/qnxvm-secure 2224
```

On the target, `ls /dev/secpolgenerate` now fails (no generator) and
`/proc/boot/secpol.bin` holds your compiled policy.

## Step 6: verify enforcement

```sh
on -T lw_blackbox_t /tmp/lw/lw_blackbox -d /tmp/latewatch &
on -T latewatchd_t  /tmp/lw/latewatchd -s demo-plant=/tmp/lw/lw_demo &
/tmp/lw/lw_rogue register
cat /dev/latewatch/status
```

Expected output (captured on QNX 8.0):

```
lw_rogue: registration refused: Operation not permitted
security policy 2480222294  type latewatchd_run_t  denied-registrations 1  last-incident 0
```

The SSH shell runs as `user_root_t`, which may connect to the daemon but was
never granted `latewatch:register`. The supervised task, started by the
daemon as `demo_plant_t`, registers normally. Try `pidin` too: the root shell
cannot see the `demo_plant_t` process, because its type has no
`xprocess_query` right over it.

## Troubleshooting

| Symptom | Cause and fix |
|---|---|
| `secpol_get_type_name` returns NULL after the transition | Open the policy before transitioning: `secpol_open(NULL, SECPOL_USE_AS_DEFAULT)`. |
| A server fails with `name_attach: Invalid argument` in secure mode | Its type needs `public_channel` and `pathspace`, plus `allow_attach <type> { /dev/name/local/<name> };`. |
| The generator's output lacks rules you expected | Rules learned in an earlier session may not be re-emitted. Keep the policy from a complete session, or start from a fresh image. |
| `secpolcompile: undefined type` | A rename removed a `type` declaration; every type used must be declared once. |
| A process "disappears" from `pidin` | Expected under a policy: the viewer lacks `xprocess_query` for that type. |

## Verification checklist

- [ ] The unauthorised client gets `EPERM`, and the daemon logs and counts it.
- [ ] The status file shows the daemon's run type, not its start type.
- [ ] Supervised tasks register, including after a restart.
- [ ] The full scenario passes with `EXPECT_REGISTER=deny`
      (`scripts/qemu.sh test ~/qnxvm-secure 2224 secure`: 33 passed, 0 failed).

## What you have achieved

You produced a least-privilege policy from observed behaviour rather than
guesswork, added an application-level permission enforced by the QNX policy,
dropped a server's privileges after start-up, and proved all three with a
negative test.
