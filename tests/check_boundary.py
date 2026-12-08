#!/usr/bin/env python3
"""Check the deadline boundary in an ordered supervisor log.

The log has one processed input per line, in the order the supervisor received them
(format: lean/Steadyhand/TraceFormat.lean). While ACTIVE, with `ticksSinceValid` already
at `deadlineTicks`, the next input decides the outcome:

  command first: age resets, no fallback;
  tick first:    fallback in that same step, and the following accepted command starts
                 recovery.

This script checks every such place in the log against those two rules and counts each
order. With --require-both it fails unless each order was seen at least once.

    tests/check_boundary.py [--require-both] <run.trace>

It reads only what the supervisor wrote; it cannot tell whether the log is complete. A log
that ends in an INCOMPLETE line (the step log filled during the run) is refused.
"""
import sys
import tomllib
from pathlib import Path

ACTIVE, HOLD_SAFE, RELAX_SAFE, RECOVERING = 0, 1, 2, 3
TICK, COMMAND = 0, 1
ACCEPTED = 1
ENTERED_HOLD, ENTERED_RELAX, RECOVERY_STARTED = 0, 1, 3
FIELDS = 28


def deadline_ticks() -> int:
    path = Path(__file__).resolve().parent.parent / "common" / "params.toml"
    with path.open("rb") as fh:
        params = tomllib.load(fh)["param"]
    return next(int(p["value"]) for p in params if p["name"] == "deadlineTicks")


def main() -> int:
    args = sys.argv[1:]
    require_both = "--require-both" in args
    paths = [a for a in args if not a.startswith("--")]
    if len(paths) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    deadline = deadline_ticks()

    command_first = tick_first = 0
    errors = []
    prev_mode, prev_age = RELAX_SAFE, 0
    awaiting_recovery = None  # line number of the fallback tick still waiting for a command
    incomplete = None  # line number of an INCOMPLETE marker

    for n, line in enumerate(Path(paths[0]).read_text().splitlines(), 1):
        if line == "R":
            prev_mode, prev_age, awaiting_recovery = RELAX_SAFE, 0, None
            continue
        if line == "INCOMPLETE":
            # The step log filled during the run: nothing in this file is evidence.
            incomplete = n
            break
        f = [int(x) for x in line.split()]
        if len(f) != FIELDS:
            errors.append(f"line {n}: {len(f)} fields, expected {FIELDS}")
            break
        kind, mode, age, reply, event = f[0], f[4], f[6], f[26], f[27]

        if awaiting_recovery is not None and kind == COMMAND and reply == ACCEPTED:
            if mode != RECOVERING or event != RECOVERY_STARTED:
                errors.append(f"line {n}: command after the fallback at line {awaiting_recovery} did not start recovery")
            awaiting_recovery = None
        elif awaiting_recovery is not None and mode not in (HOLD_SAFE, RELAX_SAFE):
            errors.append(f"line {n}: left the fallback entered at line {awaiting_recovery} without a command")
            awaiting_recovery = None

        if prev_mode == ACTIVE and kind == TICK:
            fell_back = mode in (HOLD_SAFE, RELAX_SAFE) and event in (ENTERED_HOLD, ENTERED_RELAX)
            if prev_age == deadline:
                if fell_back:
                    tick_first += 1
                    awaiting_recovery = n
                else:
                    errors.append(f"line {n}: tick past the deadline did not fall back in the same step")
            elif prev_age < deadline and mode != ACTIVE:
                errors.append(f"line {n}: tick left ACTIVE at age {prev_age}, before the deadline")
        if prev_mode == ACTIVE and kind == COMMAND and reply == ACCEPTED:
            if mode != ACTIVE or age != 0:
                errors.append(f"line {n}: accepted command in ACTIVE did not reset the age and stay ACTIVE")
            elif prev_age == deadline:
                command_first += 1

        prev_mode, prev_age = mode, age

    for e in errors:
        print(e, file=sys.stderr)
    if incomplete is not None:
        print(f"line {incomplete}: log is INCOMPLETE", file=sys.stderr)
        return 1
    print(f"deadline {deadline} ticks: command-first at the boundary {command_first}, "
          f"tick-first {tick_first}, {len(errors)} violation(s)")
    if errors:
        return 1
    if require_both and (command_first == 0 or tick_first == 0):
        print("both orders were required and one did not occur", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
