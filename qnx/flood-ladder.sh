#!/bin/bash
# The event-request flood at rising rates: one series of `qnx/measure.sh events` per rate, then
# the summary of tests/flood_ladder.py. `make measure-ladder` builds the programs and calls
# this. Not part of `make check`. This machine only.
#
#   qnx/flood-ladder.sh
#
# Environment: STEPS (the rates in order, default "500 1000 1500 2000 4000 8000 16000 max";
# fewer for a trial), RUNS (valid runs wanted per step, default 2), ATTEMPTS (at most, default
# 3), and everything qnx/measure.sh takes (SWAP_LIMIT_MB, FLOODS, DURATION, ...), passed on.
#
# Per step: `FLOOD_RATE=<rate> qnx/measure.sh events`, so every step starts on a freshly
# started guest and every run on a fresh pipeline, whatever the step before did. The step's
# output is build/measure/events-<rate>/, what the series printed build/measure/ladder/step-<rate>.log.
# After each step the guest is asked whether a supervisor, a launcher or an event_flood is
# still there.
#
# A run the supervisor Failed, a flooder ended by its timer or its count, a REFUSED run and a
# step with fewer valid runs than wanted are results: written down, and the ladder goes on to
# the next step. Nothing is repeated for its result. The ladder stops only when
#   (a) a step ends short of its valid runs and has a VOID run (host memory);
#   (b) the guest does not come up, or a copy to or from it fails, in two steps running;
#   (c) a flooder stopped on an answer other than EPERM (its `stopped` line, exit 3);
#   (d) the log rule of qnx/measure.sh held a run back (the guest's free memory);
#   (e) a supervisor, launcher or event_flood is left in the guest after a step.
# The steps not run are written down with the rule.
#
# Output: build/measure/ladder/ (steps.txt, step-<rate>.log, ladder.txt, ladder.md). An earlier
# ladder there is moved to build/measure/ladder-<its time> first. Nothing under build/ is
# ever committed. This script chooses no limit and changes no parameter.
#
# All timings are QEMU guest times on a laptop, never hardware figures.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
STEPS="${STEPS:-500 1000 1500 2000 4000 8000 16000 max}"
export RUNS="${RUNS:-2}"
export ATTEMPTS="${ATTEMPTS:-3}"
guest() { "$ROOT/qnx/run-guest.sh" ssh "$@"; }
cd "$ROOT"

for step in $STEPS; do
    case "$step" in max) ;; ''|*[!0-9]*) echo "flood-ladder.sh: step '$step' is not a rate or max" >&2; exit 2 ;; esac
done

OUT="$ROOT/build/measure/ladder"
if [ -e "$OUT" ]; then
    mv "$OUT" "$OUT-$(date -u -r "$OUT" +%Y%m%dT%H%M%SZ)" || exit 1
fi
mkdir -p "$OUT" || exit 1
{
    echo "# steadyhand flood ladder: steps $STEPS; $RUNS valid runs wanted per step, at most $ATTEMPTS attempts"
    echo "# date:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# revision:  $(git rev-parse --short HEAD)$(git diff --quiet || echo ' (uncommitted changes)')"
    echo "# void rule: host swap used above ${SWAP_LIMIT_MB:-1000} MB or less than 1500 MB available, at either reading of a run"
    echo "# host before: $(free -m | sed -n 's/^Mem: *//p' | tr -s ' ') | swap $(free -m | sed -n 's/^Swap: *//p' | tr -s ' ')"
    echo "# All times are QEMU guest times on a laptop, not hardware measurements."
} > "$OUT/steps.txt"

stop=""
trouble=0   # steps running with the guest not up or a copy failed
for step in $STEPS; do
    if [ -n "$stop" ]; then
        echo "step $step not-run $stop" >> "$OUT/steps.txt"
        continue
    fi
    echo "ladder     step $step: $(date -u +%H:%M:%SZ)"
    FLOOD_RATE="$step" qnx/measure.sh events > "$OUT/step-$step.log" 2>&1
    rc=$?
    SERIES="build/measure/events-$step"
    grep -E '^measure    (run [0-9]+: (VALID|VOID|REFUSED)|LOG RULE|FAILED|REFUSED|INCOMPLETE)' "$OUT/step-$step.log" | sed 's/^measure    /ladder       /'
    if [ "$rc" -eq 2 ]; then
        echo "step $step not-run measure.sh refused its arguments" >> "$OUT/steps.txt"
        stop="the ladder stopped at step $step: measure.sh refused its arguments"
        echo "stop $stop" >> "$OUT/steps.txt"
        continue
    fi
    ran=1
    if [ ! -d "$SERIES/run1" ] && [ "$rc" -ne 3 ]; then
        echo "step $step not-run the guest did not come up or the copy to it failed (see step-$step.log)" >> "$OUT/steps.txt"
        trouble=$((trouble + 1))
        ran=0
    else
        echo "step $step ran events-$step exit $rc" >> "$OUT/steps.txt"
        if grep -q 'copy from the guest failed' "$OUT/step-$step.log"; then trouble=$((trouble + 1)); else trouble=0; fi
    fi
    # The stop rules, in the order (a) to (e).
    if [ "$rc" -eq 1 ] && grep -qs '^verdict VOID' "$SERIES"/run*/host.txt; then
        stop="rule (a): step $step ended short of its valid runs with a VOID run (host memory)"
    elif [ "$trouble" -ge 2 ]; then
        stop="rule (b): the guest did not come up, or a copy to or from it failed, in two steps running"
    elif grep -qs '^event-flood stopped ' "$SERIES"/run*/*.evflood; then
        stop="rule (c): a flooder of step $step stopped on an answer other than EPERM"
    elif [ "$rc" -eq 3 ]; then
        stop="rule (d): the log rule held a run of step $step back (free memory of the guest)"
    elif [ "$ran" -eq 1 ]; then
        # The guest's answer ends with `echo asked`, so an ssh that did not get through is told
        # from a guest with nothing left.
        left="$(guest "pidin -F '%n' | grep -E 'supervisor|launcher|event_flood' | sort | uniq -c | tr -s ' \n' ' '; echo asked" 2>&1)"
        case "$left" in
            asked) echo "# leftover check after step $step: none" >> "$OUT/steps.txt" ;;
            *asked) stop="rule (e): left in the guest after step $step: ${left%asked}" ;;
            *)  echo "# leftover check after step $step: the guest did not answer" >> "$OUT/steps.txt"
                trouble=$((trouble + 1))
                [ "$trouble" -ge 2 ] && stop="rule (b): the guest did not come up, or a copy to or from it failed, in two steps running" ;;
        esac
    fi
    if [ -n "$stop" ]; then
        echo "ladder     STOP: $stop" >&2
        echo "stop $stop" >> "$OUT/steps.txt"
    fi
done
echo "# host after: $(free -m | sed -n 's/^Mem: *//p' | tr -s ' ') | swap $(free -m | sed -n 's/^Swap: *//p' | tr -s ' ')" >> "$OUT/steps.txt"

python3 tests/flood_ladder.py "$OUT" > /dev/null
summary=$?
sed -n '/^ladder: /,$p' "$OUT/ladder.txt" | sed 's/^/ladder     /'
echo "ladder     summary: $OUT/ladder.txt and $OUT/ladder.md"
[ -n "$stop" ] && exit 1
exit "$summary"
