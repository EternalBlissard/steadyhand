#!/bin/bash
# Timing measurement on the real pipeline in the QNX guest. `make measure` builds the programs
# and calls `measure.sh baseline`, `make measure-load` calls `measure.sh load`, `make
# measure-events` calls `measure.sh events`. Not part of `make check`. This machine only.
#
#   qnx/measure.sh baseline    the unloaded pipeline: nothing but the launcher's pipeline runs in
#                              the guest while a run is measured
#   qnx/measure.sh load        the same pipeline and the same series, with the starvation load
#                              (cpu-load, started by the launcher on `faultctl flood`) asked for
#                              LOADS times in every run
#   qnx/measure.sh events      the same pipeline and the same series, with a flood of event
#                              requests from a process that is not the launcher
#                              (fixtures/event_flood.cpp; the supervisor refuses each request)
#                              FLOODS times in every run
#
# Environment: RUNS (valid runs wanted, default 5), ATTEMPTS (at most, default 8), DURATION
# (seconds per run, default 120), PORT (host port for hand-sim's telemetry, default 9300),
# SWAP_LIMIT_MB (a run is void above this much host swap used; default 1000, the standing rule
# since Dec 14, 500 before. Another value is the owner's to give for a day; it is written into series.txt, into every
# run's host.txt and so into the report). For `load` also: LOADS (loads per run, default 10),
# LOAD_FIRST_S (seconds from the launcher's start to the first request, default 12) and
# LOAD_EVERY_S (seconds between requests, default 10). For `events`: FLOODS (floods per run,
# default 10) with the same LOAD_FIRST_S and LOAD_EVERY_S (here: from the launcher's start to
# the first flood's start, and from one flood's start to the next one's); FLOOD_RATE (unset:
# the flooder runs with no argument, 2000 a second, and everything is as described below.
# Set: `event_flood <FLOOD_RATE>`, requests a second, a multiple of 100 from 100 to 16000, or
# `max`; see "With FLOOD_RATE" below).
#
# The series:
#   1. The guest is stopped and started (a fresh guest), the programs are copied to
#      /data/steadyhand-measure, and fixtures/clock_probe.cpp runs once with no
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
#   5. Arrival on the host, in both modes and every run: the listener stamps every telemetry
#      line (run<N>/telemetry.stamps), and the launcher's standard output passes
#      tests/stamp_lines.py on its way from the ssh session to status-lines.txt, which stays
#      byte for byte what ssh wrote (run<N>/status.stamps). Both stamps are the host's
#      time.monotonic_ns() when the reader had the line whole. Right before the launcher is
#      told to end, host.txt gets `stop_host_ns <ns>` from the same clock. The stamper ends
#      with the ssh session, before the verdict; `launcher_exit` is still ssh's own status.
#      tests/host_gaps.py then writes host-gaps.txt and host-gaps.md, anew every time: the
#      gaps between arrivals, no bridge and no browser running. It changes no verdict.
#
# `load` differs from `baseline` in this only:
#   - faultctl and cpu-load are copied to the guest directory as well;
#   - per run a second ssh session starts, LOAD_FIRST_S seconds after the launcher's, one guest
#     shell loop: LOADS times `./faultctl flood 1`, with `sleep LOAD_EVERY_S` between, each
#     answer appended to /dev/shmem/load<N>.flood. That session's shell, its `sleep` and
#     faultctl are the only processes this script adds in the guest during the measured time;
#     they run at the shell's priority and are not pinned to a CPU. cpu-load itself is the
#     launcher's child (launcher/main.cpp, load/main.cpp: 2000 ms, FIFO 15, CPU 1);
#   - the load windows are the load's own `start … startNs` and `end … endNs` lines in the
#     launcher's -l file (load<N>.log, where the launcher sends its children's output), never
#     this host's clock or the loop's sleeps. Loads are not aligned with the replay's joins;
#   - a run is REFUSED also when an answer is not `accepted`, a start line has no end line or
#     there are not LOADS load windows. tests/measure_report.py sorts every sample into "in a
#     load", "after a load" and "between loads" (see its header);
#   - the prefix in the guest is /dev/shmem/load<N>, the output build/measure/load/.
#
# `events` differs from `baseline` in this only:
#   - event_flood is copied to the guest directory as well;
#   - per run a second ssh session starts, LOAD_FIRST_S seconds after the launcher's, one guest
#     shell loop: FLOODS times `./event_flood &`, with `sleep LOAD_EVERY_S` between and a
#     `wait` at the end, the output appended to /dev/shmem/evf<N>.evflood. That session's shell, its `sleep` and event_flood
#     are the only processes this script adds in the guest during the measured time; they run
#     at the shell's priority and are not pinned to a CPU; the flooder prints what the kernel
#     reports for it. The launcher is told nothing: the flooder opens the supervisor's name
#     itself and every request is refused (2000 ms, 20 requests every 10 ms, at most 4000);
#   - the flood windows are the flooder's own `start … startNs` and `end … endNs` lines;
#   - a run is REFUSED also when a start line has no end line, there are not FLOODS windows, a
#     flood had an answer other than EPERM, or the supervisor's log does not have as many
#     REFUSED lines for a flooder's pid as that flooder counted. tests/measure_report.py sorts
#     every sample into "in a flood", "after a flood" and "between floods" and adds table F;
#   - the supervisor's log grows by one line per refused request (about 0.4 MB a flood) and
#     the launcher writes many more `@status` and `@events` lines: about 8 MB a run on the host;
#   - the prefix in the guest is /dev/shmem/evf<N>, the output build/measure/events/.
#
# With FLOOD_RATE=<v> (`events` only; qnx/flood-ladder.sh runs one such series per rate):
#   - the loop runs `./event_flood <v>`; series.txt and every host.txt get `flood_rate <v>`;
#     the output is build/measure/events-<v>/;
#   - the supervisor's log grows with the rate (about 95 bytes a refused request), so before
#     each run the guest's free memory goes into host.txt as `shmem_free_kb` (/dev/shmem is
#     the guest's memory; `df -k /dev/shmem` reports 0 blocks in this guest, so the figure is
#     FreeMem of `pidin info`), and a run starts only if that is at least four times the
#     bound of the run's log: rate * 2 * FLOODS * 100 bytes, for `max` 100000 * FLOODS * 100
#     bytes (the flooder's own count bound). Otherwise no run is started and the series ends
#     with exit status 3.
#
# Every path written in the guest during a run is under /dev/shmem, the guest's memory file
# system: the records of the supervisor, hand-sim and classifier, the launcher's log and its
# pid file, under `load` the answers to faultctl, under `events` the flooders' lines. The guest's disk is written before the series only (the programs).
#
# Output: build/measure/baseline/, build/measure/load/ or build/measure/events/ (run<N>/, clock_probe.txt,
# report.txt, report.md, host-gaps.txt, host-gaps.md). An earlier series there is kept: it is moved to
# build/measure/<name>-<its time> first.
# Nothing under build/ is ever committed; figures for docs/qemu-timing.md are taken from
# report.md by hand. This script chooses no limit and changes no parameter.
#
# All timings are QEMU guest times on a laptop, never hardware figures.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_DIR="${IMAGE_DIR:-$HOME/qnx-img}"
GUEST_DIR=/data/steadyhand-measure
RUNS="${RUNS:-5}"
ATTEMPTS="${ATTEMPTS:-8}"
DURATION="${DURATION:-120}"
PORT="${PORT:-9300}"
SWAP_LIMIT_MB="${SWAP_LIMIT_MB:-1000}"
LOADS="${LOADS:-10}"
LOAD_FIRST_S="${LOAD_FIRST_S:-12}"
LOAD_EVERY_S="${LOAD_EVERY_S:-10}"
FLOODS="${FLOODS:-10}"
LOAD_MS=2500   # no load and no flood is longer: their own timers (load/main.cpp, fixtures/event_flood.cpp)
STOP_WAIT_S=15
SCP=(scp -q -P 2222 -i "$IMAGE_DIR/guest_key" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
     -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
guest() { "$ROOT/qnx/run-guest.sh" ssh "$@"; }

FLOOD_RATE="${FLOOD_RATE:-}"
FLOOD_MAX_RATE=16000        # fixtures/event_flood.cpp: kFloodMaxRate
FLOOD_MAX_REQUESTS=100000   # fixtures/event_flood.cpp: kFloodMaxRequests

[ $# -eq 1 ] || { echo "usage: measure.sh baseline|load|events" >&2; exit 2; }
case "$1" in
    baseline) MODE=baseline; NAME=base; WHAT="baseline (unloaded pipeline)"; EXTRA=() ;;
    load)     MODE=load; NAME=load; EXTRA=(build/qnx/faultctl build/qnx/cpu-load)
              WHAT="starvation load ($LOADS times \`faultctl flood\` per run, the first $LOAD_FIRST_S s after the launcher's start, then $LOAD_EVERY_S s apart)" ;;
    events)   MODE=events; NAME=evf; EXTRA=(build/qnx/event_flood)
              WHAT="event-request flood ($FLOODS times \`event_flood${FLOOD_RATE:+ $FLOOD_RATE}\` per run, refused requests, the first $LOAD_FIRST_S s after the launcher's start, then $LOAD_EVERY_S s apart)" ;;
    *) echo "usage: measure.sh baseline|load|events" >&2; exit 2 ;;
esac
case "$SWAP_LIMIT_MB" in ''|*[!0-9]*) echo "measure.sh: SWAP_LIMIT_MB must be a whole number of MB" >&2; exit 2 ;; esac
if [ "$MODE" = load ]; then
    for value in "$LOADS" "$LOAD_FIRST_S" "$LOAD_EVERY_S" "$DURATION"; do
        case "$value" in ''|*[!0-9]*) echo "measure.sh: LOADS, LOAD_FIRST_S, LOAD_EVERY_S and DURATION must be whole numbers" >&2; exit 2 ;; esac
    done
    # The last load must have ended, with room for the second ssh session's start, before the stop.
    if [ "$LOADS" -lt 1 ] || [ $(( (LOAD_FIRST_S + (LOADS - 1) * LOAD_EVERY_S) * 1000 + LOAD_MS + 3000 )) -gt $((DURATION * 1000)) ]; then
        echo "measure.sh: $LOADS loads, the first after $LOAD_FIRST_S s, $LOAD_EVERY_S s apart, do not end inside $DURATION s" >&2
        exit 2
    fi
fi
if [ "$MODE" = events ]; then
    for value in "$FLOODS" "$LOAD_FIRST_S" "$LOAD_EVERY_S" "$DURATION"; do
        case "$value" in ''|*[!0-9]*) echo "measure.sh: FLOODS, LOAD_FIRST_S, LOAD_EVERY_S and DURATION must be whole numbers" >&2; exit 2 ;; esac
    done
    # The last flood must have ended, with room for the second ssh session's start, before the stop;
    # and one flood must have ended before the next starts.
    if [ "$FLOODS" -lt 1 ] || [ $((LOAD_EVERY_S * 1000)) -le "$LOAD_MS" ] || [ $(( (LOAD_FIRST_S + (FLOODS - 1) * LOAD_EVERY_S) * 1000 + LOAD_MS + 3000 )) -gt $((DURATION * 1000)) ]; then
        echo "measure.sh: $FLOODS floods, the first after $LOAD_FIRST_S s, $LOAD_EVERY_S s apart, do not end inside $DURATION s" >&2
        exit 2
    fi
fi
FLOOD_BOUND_KB=0
if [ -n "$FLOOD_RATE" ]; then
    [ "$MODE" = events ] || { echo "measure.sh: FLOOD_RATE is for \`events\` only" >&2; exit 2; }
    case "$FLOOD_RATE" in
        max) FLOOD_BOUND_KB=$((FLOOD_MAX_REQUESTS * FLOODS * 100 / 1024)) ;;
        ''|*[!0-9]*|0*|??????*) echo "measure.sh: FLOOD_RATE must be a multiple of 100 from 100 to $FLOOD_MAX_RATE, or max" >&2; exit 2 ;;
        *)  if [ "$FLOOD_RATE" -lt 100 ] || [ "$FLOOD_RATE" -gt "$FLOOD_MAX_RATE" ] || [ $((FLOOD_RATE % 100)) -ne 0 ]; then
                echo "measure.sh: FLOOD_RATE must be a multiple of 100 from 100 to $FLOOD_MAX_RATE, or max" >&2; exit 2
            fi
            FLOOD_BOUND_KB=$((FLOOD_RATE * 2 * FLOODS * 100 / 1024)) ;;
    esac
fi
cd "$ROOT"

OUT="$ROOT/build/measure/$MODE${FLOOD_RATE:+-$FLOOD_RATE}"
if [ -e "$OUT" ]; then
    mv "$OUT" "$OUT-$(date -u -r "$OUT" +%Y%m%dT%H%M%SZ)" || exit 1
fi
mkdir -p "$OUT" || exit 1

echo "measure    $WHAT: $RUNS valid runs of $DURATION s wanted, at most $ATTEMPTS attempts; void above $SWAP_LIMIT_MB MB of host swap used; QEMU guest times on a laptop"
qnx/run-guest.sh stop
qnx/check.sh guest-up || exit 1
if guest "pidin -F '%n' | grep -Eq 'supervisor|launcher'"; then
    echo "measure    REFUSED: a supervisor or launcher is running in the freshly started guest" >&2
    exit 1
fi
guest "mkdir -p $GUEST_DIR && chmod 755 $GUEST_DIR" || exit 1
"${SCP[@]}" build/qnx/{supervisor,hand-sim,emg-resmgr,classifier,launcher,clock_probe} \
    data/sample/replay_p18.{emg,joins} "${EXTRA[@]}" "root@127.0.0.1:$GUEST_DIR/" || { echo "measure    FAILED: copy to the guest" >&2; exit 1; }

{
    echo "# steadyhand measurement series: $WHAT"
    echo "# date:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# revision:  $(git rev-parse --short HEAD)$(git diff --quiet || echo ' (uncommitted changes)')"
    echo "# guest:     $(guest uname -a)"
    echo "# qemu:      $(qemu-system-x86_64 --version | head -1), $([ -w /dev/kvm ] && echo KVM || echo TCG), 2 vCPU, 1G"
    echo "# host:      $(uname -sr)"
    echo "# duration:  $DURATION s per run"
    echo "# void rule: host swap used above $SWAP_LIMIT_MB MB or less than 1500 MB available, at either reading"
    [ -n "$FLOOD_RATE" ] && echo "# flood_rate $FLOOD_RATE (requests a second asked of event_flood; log bound per run $FLOOD_BOUND_KB KB, four times that wanted free in the guest)"
    echo "# All times are QEMU guest times on a laptop, not hardware measurements."
} > "$OUT/series.txt"

guest "cd $GUEST_DIR && ./clock_probe" > "$OUT/clock_probe.txt" 2> "$OUT/clock_probe.err" ||
    { echo "measure    FAILED: clock_probe (see $OUT/clock_probe.err)" >&2; exit 1; }
echo "measure    clock_probe done"

valid=0
n=0
short=0
while [ "$valid" -lt "$RUNS" ] && [ "$n" -lt "$ATTEMPTS" ]; do
    if [ -n "$FLOOD_RATE" ]; then
        # The log rule: the guest's free memory, MB as `pidin info` prints it, in KB.
        free_mb="$(guest "pidin info" | sed -n 's/.*FreeMem:\([0-9]*\)MB.*/\1/p' | head -1)"
        case "$free_mb" in ''|*[!0-9]*) free_kb=-1 ;; *) free_kb=$((free_mb * 1024)) ;; esac
        if [ "$free_kb" -lt $((FLOOD_BOUND_KB * 4)) ]; then
            echo "measure    LOG RULE: $free_kb KB free in the guest before run $((n + 1)) (-1: not read), $((FLOOD_BOUND_KB * 4)) KB wanted (four times the run's log bound); no run started" >&2
            echo "# log_rule shmem_free_kb $free_kb wanted_kb $((FLOOD_BOUND_KB * 4)) before run $((n + 1))" >> "$OUT/series.txt"
            short=1
            break
        fi
    fi
    n=$((n + 1))
    RUN="$OUT/run$n"
    mkdir -p "$RUN"
    {
        echo "run $n"
        echo "started $(date -u +%Y-%m-%dT%H:%M:%SZ)"
        echo "duration_s $DURATION"
        echo "swap_limit_mb $SWAP_LIMIT_MB"
        [ "$MODE" = load ] && echo "loads $LOADS"
        [ "$MODE" = events ] && echo "floods $FLOODS"
        [ -n "$FLOOD_RATE" ] && echo "flood_rate $FLOOD_RATE" && echo "shmem_free_kb $free_kb"
        free -m | sed -n 's/^\(Mem:\|Swap:\)/before \1/p'
    } > "$RUN/host.txt"

    python3 tests/telemetry_listen.py "$PORT" $((DURATION + STOP_WAIT_S)) "$RUN/telemetry.stamps" > "$RUN/telemetry.txt" 2>&1 &
    LISTENER=$!
    sleep 0.5
    # The subshell ends when ssh and the stamper have both ended; its status is ssh's.
    ( guest "cd $GUEST_DIR && echo \$\$ > /dev/shmem/$NAME$n.pid && exec ./launcher -b . -f replay_p18.emg -j replay_p18.joins -o /dev/shmem/$NAME$n -l /dev/shmem/$NAME$n.log -s -t 10.0.2.2:$PORT" \
          2> "$RUN/ssh.err" < /dev/null | python3 tests/stamp_lines.py "$RUN/status.stamps" > "$RUN/status-lines.txt"
      exit "${PIPESTATUS[0]}" ) &
    SSH=$!

    if [ "$MODE" = load ]; then
        # The one thing started in the guest during the measured time: the loop that asks for the loads.
        ( sleep "$LOAD_FIRST_S"
          guest "cd $GUEST_DIR && i=0; while [ \$i -lt $LOADS ]; do ./faultctl flood 1 >> /dev/shmem/$NAME$n.flood 2>&1; i=\$((i + 1)); [ \$i -lt $LOADS ] && sleep $LOAD_EVERY_S; done; true" \
              > "$RUN/loop.txt" 2>&1 < /dev/null ) &
        LOOP=$!
    fi

    if [ "$MODE" = events ]; then
        # The one thing started in the guest during the measured time: the loop that runs the floods.
        ( sleep "$LOAD_FIRST_S"
          guest "cd $GUEST_DIR && i=0; while [ \$i -lt $FLOODS ]; do ./event_flood${FLOOD_RATE:+ $FLOOD_RATE} >> /dev/shmem/$NAME$n.evflood 2>&1 & i=\$((i + 1)); [ \$i -lt $FLOODS ] && sleep $LOAD_EVERY_S; done; wait; true" \
              > "$RUN/loop.txt" 2>&1 < /dev/null ) &
        LOOP=$!
    fi

    sleep "$DURATION"   # the measured time: baseline starts nothing in the guest, load and events only the loop above

    if [ "$MODE" != baseline ]; then
        kill -0 "$LOOP" 2>/dev/null && { echo "measure    run $n: the $MODE loop had not ended at the stop" >&2; echo "loop not-ended" >> "$RUN/host.txt"; kill "$LOOP" 2>/dev/null; }
        wait "$LOOP" 2>/dev/null
    fi

    echo "stop_host_ns $(python3 -c 'import time; print(time.monotonic_ns())')" >> "$RUN/host.txt"
    guest "kill -TERM \$(cat /dev/shmem/$NAME$n.pid)"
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

    "${SCP[@]}" "root@127.0.0.1:/dev/shmem/$NAME$n.*" "$RUN/" || echo "measure    run $n: copy from the guest failed" >&2
    # Deleted in the guest: this run's records in /dev/shmem, now copied to the host.
    guest "rm -f /dev/shmem/$NAME$n.*"

    verdict="$(python3 tests/measure_report.py --verdict "$RUN" 2>&1)"
    echo "verdict $verdict" >> "$RUN/host.txt"
    echo "measure    run $n: $verdict"
    case "$verdict" in VALID*) valid=$((valid + 1)) ;; esac
done

python3 tests/measure_report.py "$OUT" > "$OUT/report.txt"
report=$?
tail -n 12 "$OUT/report.txt" | sed 's/^/measure    /'
echo "measure    report: $OUT/report.txt and $OUT/report.md"
python3 tests/host_gaps.py "$OUT" > /dev/null
gaps=$?
sed -n '/^host-gaps: /,$p' "$OUT/host-gaps.txt" | sed 's/^/measure    /'
echo "measure    arrival on the host: $OUT/host-gaps.txt and $OUT/host-gaps.md (exit $gaps)"
[ "$short" -eq 1 ] && exit 3
if [ "$valid" -lt "$RUNS" ]; then
    echo "measure    INCOMPLETE SERIES: $valid valid run(s) of $RUNS after $n attempts. Free memory on the host and run it again." >&2
    exit 1
fi
exit "$report"
