#!/bin/bash
# SPDX-License-Identifier: MIT
#
# Boot an mkqnximage QEMU image and run the latewatch tests inside it.
# Runs on a Linux host (or WSL2) with qemu-system-x86_64 installed.
#
#   scripts/qemu.sh start   <image_dir> [port]
#   scripts/qemu.sh stop    <image_dir>
#   scripts/qemu.sh test    <image_dir> [port] [policy]   policy: none|secure
#   scripts/qemu.sh shell   <image_dir> [port]
#
# Environment: SSH_KEY (default ~/.ssh/id_ed25519), the private key whose
# public half was passed to mkqnximage --ssh-ident.
set -u
ACT=${1:?action}; IMG=${2:?image dir}; PORT=${3:-2222}; POLICY=${4:-none}
REPO=${LATEWATCH_REPO:-$(cd "$(dirname "$0")/.." && pwd)}
KEY=${SSH_KEY:-$HOME/.ssh/id_ed25519}
PIDF="$IMG/output/qemu-latewatch.pid"
SSH=(ssh -i "$KEY" -p "$PORT" -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR root@127.0.0.1)
SCP=(scp -q -i "$KEY" -P "$PORT" -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)

case "$ACT" in
start)
    KVM=""; [ -w /dev/kvm ] && KVM="-enable-kvm -cpu host"
    qemu-system-x86_64 $KVM -smp 2 -m 1024 \
        -drive file="$IMG/output/disk-qemu.vmdk",if=ide,id=drv0 \
        -netdev user,id=net0,hostfwd=tcp::"$PORT"-:22 -device virtio-net-pci,netdev=net0 \
        -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
        -kernel "$IMG/output/ifs.bin" -display none -serial file:"$IMG/output/console.log" \
        -pidfile "$PIDF" -daemonize || exit 1
    for i in $(seq 1 45); do
        sleep 2
        "${SSH[@]}" -o ConnectTimeout=3 true 2>/dev/null && { echo "QNX up after $((i * 2)) s"; exit 0; }
    done
    echo "QNX did not come up; see $IMG/output/console.log"; exit 1 ;;
stop)
    [ -f "$PIDF" ] && kill "$(cat "$PIDF")" && rm -f "$PIDF" && echo stopped ;;
shell)
    "${SSH[@]}" ;;
test)
    BIN="$REPO/build/x86_64"
    "${SSH[@]}" 'mkdir -p /tmp/lw && rm -f /tmp/lw/*' || exit 1
    tr -d '\r' < "$REPO/tests/system/scenario.sh" > /tmp/lw-scenario.sh
    "${SCP[@]}" "$BIN"/latewatchd "$BIN"/lw_demo "$BIN"/lw_rogue "$BIN"/lw_blackbox "$BIN"/lw_top \
        "$BIN"/test_core /tmp/lw-scenario.sh root@127.0.0.1:/tmp/lw/ || exit 1
    if [ "$POLICY" = secure ]; then
        ENVS="LWD_PREFIX='on -T latewatchd_t' BB_PREFIX='on -T lw_blackbox_t' EXPECT_REGISTER=deny"
    else
        ENVS="EXPECT_REGISTER=allow"
    fi
    "${SSH[@]}" "chmod +x /tmp/lw/*; echo '== unit tests'; /tmp/lw/test_core && echo '== system scenario' && $ENVS sh /tmp/lw/lw-scenario.sh /tmp/lw" ;;
*)
    echo "unknown action $ACT"; exit 2 ;;
esac
