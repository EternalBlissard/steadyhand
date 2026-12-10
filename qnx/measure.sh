#!/bin/bash
# Timing measurement on the real pipeline in the QNX guest. `make measure` builds the programs
# and calls `measure.sh baseline`. Not part of `make check`. This machine only.
#
#   qnx/measure.sh baseline    the unloaded pipeline: nothing but the launcher's pipeline runs in
#                              the guest while a run is measured
#
# Environment: RUNS (valid runs wanted, default 5), ATTEMPTS (at most, default 8), DURATION
# (seconds per run, default 120), PORT (host port for hand-sim's telemetry, default 9300),
# SWAP_LIMIT_MB (a run is void above this much host swap used; default 500, the standing rule.
# Another value is the owner's to give for a day; it is written into series.txt, into every
# run's host.txt and so into the report).
#
# The series:
#   1. The guest is stopped and started (a fresh guest), the programs are copied to
#      /data/home/root/steadyhand-measure, and fixtures/clock_probe.cpp runs once with no
#      pipeline up; its output is kept as clock_probe.txt.
#   2. Per run <N>: `free -m` on the host (the Mem: and Swap: lines are kept as they are); a
#      host listener for the telemetry (tests/telemetry_listen.py); in the guest, over one ssh
#      session as in `make run`,
#        launcher -b . -f replay_p18.emg -j replay_p18.joins -o /dev/shmem/base<N>
#                 -l /dev/shmem/base<N>.log -s -t 10.0.2.2:<port>
#      then DURATION seconds in which this script starts nothing in the guest; SIGTERM to the
#      launcher (the one new guest process, a `kill`, after the measured time); `free -m`
#      again; only then are /dev/shmem/base<N>.* copied to the run's directory here and,
#      Deleted in the guest: those copied files, so the next run starts with the memory file
#      system as empty as the first.
#   3. Each run gets a verdict from tests/measure_report.py --verdict:
#        VOID     a `free -m` reading before or after it had swap used above SWAP_LIMIT_MB or
#                 less than 1500 MB available. Kept, listed, in no figure.
#        REFUSED  its records do not agree, or its step log is INCOMPLETE. Kept, listed, in no
#                 figure. Never repaired.
#        VALID    everything else, a run the supervisor Failed included (marked in the report).
#      The series ends with RUNS valid runs, or after ATTEMPTS attempts (exit 1: free memory
#      on the host and run it again).
#   4. tests/measure_report.py writes report.txt and report.md, anew every time.
#
# Every path written in the guest during a run is under /dev/shmem, the guest's memory file
# system: the records of the supervisor, hand-sim and classifier, the launcher's log and its
# pid file. The guest's disk is written before the series only (the programs).
#
# Output: build/measure/baseline/ (run<N>/, clock_probe.txt, report.txt, report.md). An
# earlier series there is kept: it is moved to build/measure/baseline-<its time> first.
# Nothing under build/ is ever committed; figures for docs/qemu-timing.md are taken from
# report.md by hand. This script chooses no limit and changes no parameter.
#
# All timings are QEMU guest times on a laptop, never hardware figures.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
GUEST_DIR=/data/home/root/steadyhand-measure
RUNS="${RUNS:-5}"
ATTEMPTS="${ATTEMPTS:-8}"
DURATION="${DURATION:-120}"
PORT="${PORT:-9300}"
SWAP_LIMIT_MB="${SWAP_LIMIT_MB:-500}"
STOP_WAIT_S=15
SCP=(scp -q -P 2222 -i "$IMAGE_DIR/guest_key" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
     -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
guest() { "$ROOT/qnx/run-guest.sh" ssh "$@"; }

[ "${1:-}" = baseline ] && [ $# -eq 1 ] || { echo "usage: measure.sh baseline" >&2; exit 2; }
case "$SWAP_LIMIT_MB" in ''|*[!0-9]*) echo "measure.sh: SWAP_LIMIT_MB must be a whole number of MB" >&2; exit 2 ;; esac
cd "$ROOT"

OUT="$ROOT/build/measure/baseline"
if [ -e "$OUT" ]; then
    mv "$OUT" "$OUT-$(date -u -r "$OUT" +%Y%m%dT%H%M%SZ)" || exit 1
fi
mkdir -p "$OUT" || exit 1

echo "measure    baseline: $RUNS valid runs of $DURATION s wanted, at most $ATTEMPTS attempts; void above $SWAP_LIMIT_MB MB of host swap used; QEMU guest times on a laptop"
qnx/run-guest.sh stop
qnx/check.sh guest-up || exit 1
if guest "pidin -F '%n' | grep -Eq 'supervisor|launcher'"; then
    echo "measure    REFUSED: a supervisor or launcher is running in the freshly started guest" >&2
    exit 1
fi
guest "mkdir -p $GUEST_DIR" || exit 1
"${SCP[@]}" build/qnx/{supervisor,hand-sim,emg-resmgr,classifier,launcher,clock_probe} \
    data/sample/replay_p18.{emg,joins} "root@127.0.0.1:$GUEST_DIR/" || { echo "measure    FAILED: copy to the guest" >&2; exit 1; }

{
    echo "# steadyhand measurement series: baseline (unloaded pipeline)"
    echo "# date:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# revision:  $(git rev-parse --short HEAD)$(git diff --quiet || echo ' (uncommitted changes)')"
    echo "# guest:     $(guest uname -a)"
    echo "# qemu:      $(qemu-system-x86_64 --version | head -1), $([ -w /dev/kvm ] && echo KVM || echo TCG), 2 vCPU, 1G"
    echo "# host:      $(uname -sr)"
    echo "# duration:  $DURATION s per run"
    echo "# void rule: host swap used above $SWAP_LIMIT_MB MB or less than 1500 MB available, at either reading"
    echo "# All times are QEMU guest times on a laptop, not hardware measurements."
} > "$OUT/series.txt"

guest "cd $GUEST_DIR && ./clock_probe" > "$OUT/clock_probe.txt" 2> "$OUT/clock_probe.err" ||
    { echo "measure    FAILED: clock_probe (see $OUT/clock_probe.err)" >&2; exit 1; }
echo "measure    clock_probe done"

valid=0
n=0
while [ "$valid" -lt "$RUNS" ] && [ "$n" -lt "$ATTEMPTS" ]; do
    n=$((n + 1))
    RUN="$OUT/run$n"
    mkdir -p "$RUN"
    {
        echo "run $n"
        echo "started $(date -u +%Y-%m-%dT%H:%M:%SZ)"
        echo "duration_s $DURATION"
        echo "swap_limit_mb $SWAP_LIMIT_MB"
        free -m | sed -n 's/^\(Mem:\|Swap:\)/before \1/p'
    } > "$RUN/host.txt"

    python3 tests/telemetry_listen.py "$PORT" $((DURATION + STOP_WAIT_S)) > "$RUN/telemetry.txt" 2>&1 &
    LISTENER=$!
    sleep 0.5
    guest "cd $GUEST_DIR && echo \$\$ > /dev/shmem/base$n.pid && exec ./launcher -b . -f replay_p18.emg -j replay_p18.joins -o /dev/shmem/base$n -l /dev/shmem/base$n.log -s -t 10.0.2.2:$PORT" \
        > "$RUN/status-lines.txt" 2> "$RUN/ssh.err" < /dev/null &
    SSH=$!

    sleep "$DURATION"   # the measured time: nothing is started in the guest

    guest "kill -TERM \$(cat /dev/shmem/base$n.pid)"
    for _ in $(seq 1 $((STOP_WAIT_S * 10))); do
        kill -0 "$SSH" 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 "$SSH" 2>/dev/null; then
        echo "measure    run $n: the launcher's ssh session did not end after $STOP_WAIT_S s; closing it" >&2
        kill "$SSH" 2>/dev/null
        echo "stop not-clean" >> "$RUN/host.txt"
    fi
    wait "$SSH" 2>/dev/null
    echo "launcher_exit $?" >> "$RUN/host.txt"
    free -m | sed -n 's/^\(Mem:\|Swap:\)/after \1/p' >> "$RUN/host.txt"
    kill "$LISTENER" 2>/dev/null
    wait "$LISTENER" 2>/dev/null

    "${SCP[@]}" "root@127.0.0.1:/dev/shmem/base$n.*" "$RUN/" || echo "measure    run $n: copy from the guest failed" >&2
    # Deleted in the guest: this run's records in /dev/shmem, now copied to the host.
    guest "rm -f /dev/shmem/base$n.*"

    verdict="$(python3 tests/measure_report.py --verdict "$RUN" 2>&1)"
    echo "verdict $verdict" >> "$RUN/host.txt"
    echo "measure    run $n: $verdict"
    case "$verdict" in VALID*) valid=$((valid + 1)) ;; esac
done

python3 tests/measure_report.py "$OUT" > "$OUT/report.txt"
report=$?
tail -n 12 "$OUT/report.txt" | sed 's/^/measure    /'
echo "measure    report: $OUT/report.txt and $OUT/report.md"
if [ "$valid" -lt "$RUNS" ]; then
    echo "measure    INCOMPLETE SERIES: $valid valid run(s) of $RUNS after $n attempts. Free memory on the host and run it again." >&2
    exit 1
fi
exit "$report"
