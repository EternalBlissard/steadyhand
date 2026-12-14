#!/bin/bash
# Boot the image built by build-image.sh under QEMU with user-mode networking.
# No bridge and no sudo. Forwards, bound to host loopback only:
#   127.0.0.1:2222 -> guest 22    ssh
#   127.0.0.1:9100 -> guest 9100  reserved for the control route
# The guest reaches the host at 10.0.2.2.
#
#   qnx/run-guest.sh          start (restarts a running guest), wait for boot
#   qnx/run-guest.sh stop     stop the guest
#   qnx/run-guest.sh ssh ...  run a command in the guest
set -euo pipefail

IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
cd "$IMAGE_DIR"

SSH_OPTS=(-i guest_key -p 2222 -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
          -o UserKnownHostsFile=/dev/null -o BatchMode=yes -o ConnectTimeout=15 -o LogLevel=ERROR)

stop_guest() {
    if [ -f output/qemu.pid ] && kill "$(cat output/qemu.pid)" 2>/dev/null; then sleep 1; fi
    rm -f output/qemu.pid
}

case "${1:-start}" in
stop)
    stop_guest
    exit 0
    ;;
ssh)
    shift
    exec ssh "${SSH_OPTS[@]}" root@127.0.0.1 "$@"
    ;;
start) ;;
*)
    echo "usage: run-guest.sh [start|stop|ssh <command>]" >&2
    exit 2
    ;;
esac

stop_guest
rm -f output/qemu.out

if [ -w /dev/kvm ]; then
    ACCEL=(--enable-kvm --cpu host)
    echo "acceleration: KVM"
else
    ACCEL=(--cpu max)
    echo "acceleration: none (TCG); expect slow and uneven timing"
fi

# The disk is opened as the raw extent, not through disk-qemu.vmdk: QEMU rewrites that 512-byte
# descriptor on guest starts and each rewrite inserted a parentCID line, until the extent line was
# pushed out of the file and the guest found no disk (seen 2026-12-10).
CMD=(qemu-system-x86_64 -smp 2 "${ACCEL[@]}" -m 1G
     -drive file=output/disk-qemu,format=raw,if=ide,id=drv0
     -netdev "user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:9100-:9100"
     -device virtio-net-pci,netdev=net0,mac=52:54:00:17:fa:f3
     -pidfile output/qemu.pid -nographic -kernel output/ifs.bin
     -serial file:output/qemu.out
     -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0)
echo "QEMU command: ${CMD[*]}"
nohup setsid "${CMD[@]}" >/dev/null 2>output/qemu.err </dev/null &

for i in $(seq 1 60); do
    sleep 1
    if grep -q "Startup complete" output/qemu.out 2>/dev/null; then
        echo "guest up after ${i}s; console log: $IMAGE_DIR/output/qemu.out"
        exit 0
    fi
done
echo "guest did not finish booting" >&2
cat output/qemu.err >&2
exit 1
