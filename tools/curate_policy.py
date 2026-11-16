#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Turn a secpolgenerate policy into the reviewed latewatch policy.

secpolgenerate (mkqnximage --secpol=develop) records what the system really
did while tests/system/scenario.sh ran. This script renames the generated
latewatch types to readable names, removes the duplicates the renaming
creates, adds a header and the status-file mount point, and writes the result.

Usage: curate_policy.py generated_policy.txt out.secpol "<target description>"
Then:  secpolcompile -o secpol.bin out.secpol
"""
import re
import sys

RENAMES = [
    ("latewatchd_t__run__task", "demo_plant_t"),
    ("latewatchd_t__task", "demo_plant_t"),
    ("latewatchd_t__run", "latewatchd_run_t"),
]

HEADER = """# SPDX-License-Identifier: MIT
#
# Security policy for latewatch on {target}.
#
# Produced by tools/curate_policy.py from the output of secpolgenerate
# (mkqnximage --secpol=develop) recorded while tests/system/scenario.sh ran,
# then reviewed. latewatch types:
#
#   latewatchd_t      started with `on -T latewatchd_t latewatchd`
#   latewatchd_run_t  after secpol_transition_type(): no pathspace; may spawn
#                     tasks only as demo_plant_t
#   demo_plant_t      supervised task: may connect to latewatchd and holds the
#                     custom permission latewatch:register, nothing else
#   lw_blackbox_t     timing-fault recorder: kernel trace access
#   user_root_t       ssh root shell: may connect and read status, but is NOT
#                     granted latewatch:register
#
# Compile on the host: secpolcompile -o secpol.bin <this file>

"""

FOOTER = """
# latewatch status file: readable by owner (root) and group only
mount_point 0:0 { u::r g::r } /dev/latewatch/status;
"""


def curate(text: str) -> str:
    for old, new in RENAMES:
        text = text.replace(old, new)
    lines, seen_types = [], set()
    for line in text.splitlines():
        m = re.fullmatch(r"type (\w+);", line.strip())
        if m:
            if m.group(1) in seen_types:
                continue
            seen_types.add(m.group(1))
        # settypeid lists may now repeat a name
        m = re.match(r"(\s*settypeid:)(.*)$", line)
        if m:
            names = list(dict.fromkeys(n.strip() for n in m.group(2).split(",")))
            line = m.group(1) + ",".join(names)
        lines.append(line)
    out = "\n".join(lines)
    # Rule blocks that became identical after renaming: keep the first.
    blocks = re.split(r"(?=^# === Rules for type )", out, flags=re.M)
    kept, seen_blocks = [], set()
    for b in blocks:
        key = b.strip()
        if key.startswith("# === Rules") and key in seen_blocks:
            continue
        seen_blocks.add(key)
        kept.append(b)
    return "".join(kept).rstrip() + "\n"


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    with open(sys.argv[1], encoding="utf-8") as f:
        body = curate(f.read())
    with open(sys.argv[2], "w", encoding="ascii", newline="\n") as f:
        f.write(HEADER.format(target=sys.argv[3]) + body + FOOTER)
    return 0


if __name__ == "__main__":
    sys.exit(main())
