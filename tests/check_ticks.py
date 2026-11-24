#!/usr/bin/env python3
"""Spacing between consecutive ticks in an ordered supervisor log.

    tests/check_ticks.py [--max-ms <n>] <dir> <name>

Reads <dir>/<name>.trace (one processed input per line; a tick line has first field 0) and
<dir>/<name>.times (one line per trace line: microseconds since the supervisor started, then
the force sample number or -1). The stamp is taken when the supervisor handles the tick, so
a tick that had to wait behind other work shows up as a longer spacing before it and a
shorter one after.

Prints the number of ticks and the largest and 99th-percentile spacing. With --max-ms the
exit status is 1 if the largest spacing is above <n> milliseconds, or if there are fewer
than two ticks to compare.

Ticks are logged only while a run is active. A spacing is measured only between two ticks
of the same run, never across an `R` line. A log that ends in an INCOMPLETE line is refused.
Times are whatever clock the target had: for the QEMU guest, guest times.
"""
import math
import sys
from pathlib import Path

TICK = "0"


def tick_spacings_us(trace_lines, times_lines):
    """Spacings in microseconds between consecutive ticks of the same run, and the tick count."""
    if len(trace_lines) != len(times_lines):
        raise ValueError(f"trace has {len(trace_lines)} lines, times has {len(times_lines)}")
    spacings, ticks, last = [], 0, None
    for n, (t, at) in enumerate(zip(trace_lines, times_lines), 1):
        if t == "INCOMPLETE" or at == "INCOMPLETE":
            raise ValueError("the log is INCOMPLETE")
        if t == "R":
            if at != "R":
                raise ValueError(f"line {n}: run start in the trace only")
            last = None
            continue
        fields = at.split()
        if len(fields) != 2 or not fields[0].isdigit():
            raise ValueError(f"line {n}: bad times line '{at}'")
        if t.split(" ", 1)[0] != TICK:
            continue
        us = int(fields[0])
        ticks += 1
        if last is not None:
            if us < last:
                raise ValueError(f"line {n}: time goes backwards")
            spacings.append(us - last)
        last = us
    return spacings, ticks


def percentile(values, q):
    """Nearest-rank percentile of a non-empty list."""
    ordered = sorted(values)
    return ordered[max(0, math.ceil(q / 100 * len(ordered)) - 1)]


def main(argv):
    max_ms = None
    args = argv[1:]
    if len(args) >= 2 and args[0] == "--max-ms":
        try:
            max_ms = float(args[1])
        except ValueError:
            print(f"check_ticks: --max-ms needs a number, got '{args[1]}'")
            return 2
        args = args[2:]
    if len(args) != 2:
        print(__doc__.strip().splitlines()[2].strip(), file=sys.stderr)
        return 2
    base = Path(args[0]) / args[1]
    try:
        trace = Path(f"{base}.trace").read_text().splitlines()
        times = Path(f"{base}.times").read_text().splitlines()
        spacings, ticks = tick_spacings_us(trace, times)
    except (OSError, ValueError) as e:
        print(f"ticks FAIL: {e}")
        return 2 if isinstance(e, OSError) else 1
    if not spacings:
        print(f"ticks: {ticks} tick(s), no spacing to measure" + (" FAIL" if max_ms is not None else ""))
        return 1 if max_ms is not None else 0
    largest = max(spacings) / 1000
    line = (f"ticks: {ticks}, spacing largest {largest:.3f} ms, "
            f"99th percentile {percentile(spacings, 99) / 1000:.3f} ms")
    if max_ms is None:
        print(line + " (no limit)")
        return 0
    ok = largest <= max_ms
    print(line + f", limit {max_ms:g} ms: {'ok' if ok else 'FAIL'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
