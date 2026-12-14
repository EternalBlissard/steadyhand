#!/bin/bash
# Run the model parity binary (tests/model_parity_test.cpp, built for QNX) inside the guest and
# check what it computed against the Python reference (tests/check_model_parity.py).
#
#   qnx/run-model-parity.sh
#
# Files: data/sample/replay_p18.emg (four segments of 10240 frames, 388 windows) and two noise
# files written here (two segments of 2048 frames, 34 windows each): amplitude 400, the
# synthetic case with the largest score difference on the host, and full scale. In the guest:
# the built-in checks, then --dump of every file. The dumps come back to build/qnx/model-parity/
# and are compared with Python: same samples, same features, scores within the limit, same class.
# Each guest dump is also compared with the host binary's dump of the same file
# (tests/compare_parity_dumps.py): header lines, line and field counts, window positions, CRC-32,
# the 40 features and the class must be the same text; only the six scores may differ, by no
# more than the Python limit. The largest host-to-guest score difference is reported; anything
# else that differs, or a larger score difference, is a failure.
#
# Needs: `make build/model_parity_test build/qnx/model_parity_test` done (make model-parity-qnx
# does it), guest running (qnx/run-guest.sh). Report in build/qnx/model-parity/report.txt; its
# last line is `model parity (guest): PASS` or FAIL. Exit status 0 only on PASS, 2 if the guest
# could not be reached.
#
# Removes and recreates /data/home/root/model-parity in the guest (its own directory: the
# scenario runner removes /data/home/root/steadyhand at every run).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
GUEST_DIR=/data/home/root/model-parity
OUT="$ROOT/build/qnx/model-parity"
REPLAY="$ROOT/data/sample/replay_p18.emg"
REPLAY_SEGMENT=10240
REPLAY_WINDOWS=388
NOISE_SEGMENT=2048
NOISE_WINDOWS=34
SCP=(scp -q -P 2222 -i "$IMAGE_DIR/guest_key" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
     -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
GUEST=("$ROOT/qnx/run-guest.sh" ssh)

mkdir -p "$OUT"
rm -f "$OUT"/builtin.out "$OUT"/*.dump "$OUT"/*.err "$OUT"/noise-*.emg "$OUT"/report.txt

for case in working full-scale; do
    python3 "$ROOT/tests/check_model_parity.py" --write-noise "$OUT/noise-$case.emg" --noise "$case" || exit 2
done

"${GUEST[@]}" "rm -rf $GUEST_DIR && mkdir -p $GUEST_DIR" || exit 2
"${SCP[@]}" "$ROOT/build/qnx/model_parity_test" "$REPLAY" "$OUT"/noise-{working,full-scale}.emg "root@127.0.0.1:$GUEST_DIR/" || exit 2

rc=0
say() { echo "$*" | tee -a "$OUT/report.txt"; }

{
    echo "# steadyhand model parity in the guest"
    echo "# date:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# revision:  $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo ' (uncommitted changes)')"
    echo "# guest:     $("${GUEST[@]}" uname -a)"
    echo "# qemu:      $(qemu-system-x86_64 --version | head -1), $([ -w /dev/kvm ] && echo KVM || echo TCG), 2 vCPU, 1G"
    echo "# compiler:  q++ -Vgcc_ntox86_64_cxx, $(. "${QNX_SDP:-$HOME/qnx800}/qnxsdp-env.sh" >/dev/null && ntox86_64-gcc --version | head -1), libc++"
    echo "# model:     $(grep -m1 -Eo 'kWeightsSha256\[\] = "[0-9a-f]+"' "$ROOT/common/model.h")"
    echo "# reference: Python (ml/features.py, ml/train.py, numpy float32 forward pass)"
    echo
} > "$OUT/report.txt"
cat "$OUT/report.txt"

# 1. The built-in checks, in the guest and on the host: the same count must pass.
"${GUEST[@]}" "cd $GUEST_DIR && ./model_parity_test" > "$OUT/builtin.out" 2>&1
status=$?
guest_line="$(tail -n 1 "$OUT/builtin.out")"
host_line="$("$ROOT/build/model_parity_test" 2>&1 | tail -n 1)"
if [ "$status" -eq 0 ] && [ -n "$guest_line" ] && [ "$guest_line" = "$host_line" ]; then
    say "guest built-in: $guest_line (the host's line)"
else
    rc=1
    say "FAIL guest built-in: exit $status, '$guest_line'; the host says '$host_line'"
fi

# 2. Every window of every file, guest against Python; then guest dump against host dump.
check_file() {  # <label> <file.emg> <segment> <windows>
    local label="$1" emg="$2" segment="$3" windows="$4" result status
    if ! "${GUEST[@]}" "cd $GUEST_DIR && ./model_parity_test --dump $(basename "$emg") $segment" \
         > "$OUT/$label.dump" 2> "$OUT/$label.err"; then
        rc=1
        say "FAIL $label: --dump failed in the guest: $(head -1 "$OUT/$label.err")"
        return
    fi
    result="$(python3 "$ROOT/tests/check_model_parity.py" --name "guest $label" --emg "$emg" \
              --segment "$segment" --expect-windows "$windows" "$OUT/$label.dump" 2>&1)" || rc=1
    say "$result"
    if ! "$ROOT/build/model_parity_test" --dump "$emg" "$segment" > "$OUT/$label.host.dump" 2> "$OUT/$label.host.err"; then
        rc=1
        say "FAIL guest $label: --dump failed on the host: $(head -1 "$OUT/$label.host.err")"
        return
    fi
    if cmp -s "$OUT/$label.dump" "$OUT/$label.host.dump"; then
        say "guest $label: identical to the host dump"
    else
        result="$(python3 "$ROOT/tests/compare_parity_dumps.py" --name "guest $label" \
                  "$OUT/$label.host.dump" "$OUT/$label.dump" 2>&1)"
        status=$?
        if [ "$status" -ne 0 ]; then
            rc=1
            case "$result" in FAIL*) ;; *) result="FAIL guest $label: host-to-guest comparison exit $status: $result" ;; esac
        fi
        say "$result"
    fi
}
check_file replay "$REPLAY" "$REPLAY_SEGMENT" "$REPLAY_WINDOWS"
check_file noise-working "$OUT/noise-working.emg" "$NOISE_SEGMENT" "$NOISE_WINDOWS"
check_file noise-full-scale "$OUT/noise-full-scale.emg" "$NOISE_SEGMENT" "$NOISE_WINDOWS"

if [ $rc -eq 0 ]; then say "model parity (guest): PASS"; else say "model parity (guest): FAIL"; fi
exit $rc
