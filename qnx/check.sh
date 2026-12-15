#!/bin/bash
# One command for "is everything green", with a short report.
#
#   qnx/check.sh          host tests, then the scenarios and model parity in the QNX guest
#   qnx/check.sh host     host tests only (no SDP or guest needed)
#   qnx/check.sh status   branch, working tree, guest and last check result; runs nothing
#   qnx/check.sh guest-up start the guest if it is not answering, wait for it, and push the
#                         security policy into it (qnx/secpol-push.sh)
#
# Full output goes to build/check/*.log. Exit status is 0 only if every stage passed.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
OUT="$ROOT/build/check"
mkdir -p "$OUT"
MODE="${1:-all}"

guest_answers() { qnx/run-guest.sh ssh true >/dev/null 2>&1; }

# The guest answers and the project's security policy is in force in it (qnx/secpol-push.sh:
# the image pushes its own at boot; pushed here only when the source differs from what is in
# force). A push that fails is a guest that is not up: the launcher starts nothing without
# the policy.
guest_up() {
    if guest_answers; then echo "guest      up (already running)"; qnx/secpol-push.sh; return $?; fi
    qnx/run-guest.sh start >"$OUT/guest.log" 2>&1
    for _ in $(seq 1 30); do
        if guest_answers; then echo "guest      up (started)"; qnx/secpol-push.sh; return $?; fi
        sleep 2
    done
    echo "guest      DOWN: no answer over ssh after 60 s (see build/check/guest.log)"
    return 1
}

if [ "$MODE" = status ]; then
    echo "branch     $(git branch --show-current) @ $(git rev-parse --short HEAD), $(git status --porcelain | wc -l) uncommitted file(s)"
    echo "remote     $(git rev-list --left-right --count '@{u}...HEAD' 2>/dev/null | awk '{print $2" ahead, "$1" behind"}' || echo 'no upstream')"
    if guest_answers; then echo "guest      up"; else echo "guest      down"; fi
    if [ -f "$OUT/last.txt" ]; then echo "last check $(cat "$OUT/last.txt")"; else echo "last check none recorded"; fi
    exit 0
fi

if [ "$MODE" = guest-up ]; then guest_up; exit $?; fi

rc=0
rev="$(git rev-parse --short HEAD)$([ -n "$(git status --porcelain)" ] && echo '+changes')"

if make test-host >"$OUT/host.log" 2>&1; then
    echo "host       PASS  $(grep -Eo '[0-9]+ passed' "$OUT/host.log" | tail -1), $(grep -Eo '^[0-9]+ steps.*' "$OUT/host.log" | tail -1)"
else
    echo "host       FAIL  see build/check/host.log; last lines:"
    tail -5 "$OUT/host.log" | sed 's/^/           /'
    rc=1
fi

if [ "$MODE" != host ]; then
    if guest_up; then
        if make scenarios >"$OUT/target.log" 2>&1; then verdict=PASS; else verdict=FAIL; rc=1; fi
        summary="$(grep -E '^scenario summary:' "$OUT/target.log" | tail -1)"
        agree="$(grep -c 'agree with the Lean model' "$OUT/target.log")"
        badlogs="$(grep -cE 'MISMATCH|[1-9][0-9]* violation' "$OUT/target.log")"
        echo "target     $verdict  ${summary:-no summary line}"
        echo "model      $agree log(s) agree with the Lean model, $badlogs with a mismatch or violation"
        echo "senders    $(grep -c 'senders agree' "$OUT/target.log") log(s) agree with the fixtures' records, $(grep -c 'senders DISAGREE' "$OUT/target.log") disagree; dropped-line self-check $(grep -c 'dropped-line self-check: PASS' "$OUT/target.log")/3"
        # Both captures (docs/trace.md): the result rows of trace-order and trace-order-fail, not the self-check lines.
        order_row() { grep -E "^  $1 +(kernel order|FAIL)" "$OUT/target.log" | head -1 | sed -E 's/^  [a-z-]+ +//; s/^kernel order //; s/ *\(.*$//; s/, 0 lost buffers$//' | grep . || echo 'no order line'; }
        echo "order      trace-order $(order_row trace-order); trace-order-fail $(order_row trace-order-fail), $(grep -c '^ *run [0-9]* failed on a tick: receive' "$OUT/target.log") run(s) failed on a named tick; lost buffers $(grep -E '^  trace-order(-fail)? +kernel order agrees' "$OUT/target.log" | grep -Eo '[0-9]+ lost buffers' | awk '{ n += $1 } END { print n + 0 }'); self-check $(grep -c 'order self-check: [a-z-]*: PASS' "$OUT/target.log")/8"
        if [ "$verdict" = FAIL ]; then
            grep -E 'scenario   FAIL|=== .*: FAIL|MISMATCH|[1-9][0-9]* violation|both orders|senders DISAGREE|kernel order DISAGREES|kernel-trace order: FAIL|self-check: FAIL' "$OUT/target.log" | head -8 | sed 's/^/           /'
            echo "           full output: build/check/target.log"
        fi
        # The parity binary in the guest against the Python reference (qnx/run-model-parity.sh).
        if make model-parity-qnx >"$OUT/parity.log" 2>&1; then
            windows="$(grep -E '^guest [a-z-]+: [0-9]+ windows' "$OUT/parity.log" | sed -E 's/^[^:]+: ([0-9]+) windows.*/\1/' | paste -sd+ | sed 's/+/ + /g')"
            gap="$(grep -Eo 'largest score difference [0-9.e+-]+' "$OUT/parity.log" | awk '{ if ($4 + 0 > m + 0) m = $4 } END { print m }')"
            echo "parity     PASS  $windows windows in the guest agree with Python; largest score difference $gap (limit 1e-05)"
        else
            rc=1
            echo "parity     FAIL  $(grep -m1 -E '^FAIL' "$OUT/parity.log" || tail -n 1 "$OUT/parity.log")"
            echo "           full output: build/check/parity.log"
        fi
    else
        rc=1
    fi
fi

if [ $rc -eq 0 ]; then result="PASS"; else result="FAIL"; fi
echo "$result at $rev, mode $MODE, $(date -u +%Y-%m-%dT%H:%MZ)" >"$OUT/last.txt"
echo "check      $result at $rev"
exit $rc
