#!/usr/bin/env python3
"""Compare two `model_parity_test --dump` outputs of the same file: host binary and guest binary.

    compare_parity_dumps.py [--name <label>] <host.dump> <guest.dump>

Everything but the class scores is compared as text, token by token: the header lines, the
number of lines, the number of fields per line, and on each `window` line the word `window`,
segment, start, end, CRC-32, the 40 features and the class. A feature that differs in its last
printed digit is a failure. Only the six scores are compared as numbers: each must be within
SCORE_LIMIT (the one in check_model_parity.py; equal to the limit passes).

Prints one line. Exit 0 if the dumps agree, 1 otherwise (the line starts with FAIL and names
the line of the dump and the field), 2 for unusable arguments, an unreadable file or a dump
with no `window` line.
"""
import argparse
import math
import sys
from pathlib import Path

from check_model_parity import SCORE_LIMIT

FIELDS = 52
FIRST_SCORE = 45            # token index of the first score; tokens 45..50 are the six scores
N_SCORES = 6


def field_name(i):
    """The name of token i of a `window` line."""
    if i < 5:
        return ("the word 'window'", "segment", "start", "end", "CRC-32")[i]
    if i < FIRST_SCORE:
        return f"feature {i - 5}"
    if i < FIRST_SCORE + N_SCORES:
        return f"score {i - FIRST_SCORE}"
    return "class"


class Differs(Exception):
    """The dumps disagree; the message goes after 'against the host dump, '."""


def compare(host_text, guest_text):
    """Returns (windows, differing window lines, largest score difference).

    Raises Differs at the first difference that is not a score within the limit, ValueError
    if a dump has no `window` line."""
    host = host_text.splitlines()
    guest = guest_text.splitlines()
    windows = sum(1 for line in host if line.split()[:1] == ["window"])
    if windows == 0:
        raise ValueError("no window line in the host dump")
    if not any(line.split()[:1] == ["window"] for line in guest):
        raise ValueError("no window line in the guest dump")
    differing = 0
    largest = 0.0
    for number, (h, g) in enumerate(zip(host, guest), 1):
        if h == g:
            continue
        ht, gt = h.split(), g.split()
        if ht[:1] != ["window"]:
            raise Differs(f"line {number}: header line differs ({h.strip()} / {g.strip()})")
        if len(ht) != FIELDS or len(gt) != FIELDS:
            raise Differs(f"line {number}: number of fields differs ({len(ht)} / {len(gt)}, {FIELDS} expected)")
        for i in range(FIELDS):
            if FIRST_SCORE <= i < FIRST_SCORE + N_SCORES or ht[i] == gt[i]:
                continue
            raise Differs(f"line {number}: {field_name(i)} differs ({ht[i]} / {gt[i]})")
        line_differs = False
        for i in range(FIRST_SCORE, FIRST_SCORE + N_SCORES):
            if ht[i] == gt[i]:
                continue
            line_differs = True
            try:
                d = abs(float(ht[i]) - float(gt[i]))
            except ValueError:
                d = math.nan
            if not d <= SCORE_LIMIT:            # also catches nan and inf
                if math.isfinite(d):
                    raise Differs(f"line {number}: score difference {d:.1e} above {SCORE_LIMIT:g}")
                raise Differs(f"line {number}: {field_name(i)} is not a comparable number ({ht[i]} / {gt[i]})")
            largest = max(largest, d)
        if line_differs:
            differing += 1
        # Lines that differ only in spacing count as equal: tokens are what is compared.
    if len(host) != len(guest):
        raise Differs(f"number of lines differs ({len(host)} / {len(guest)})")
    return windows, differing, largest


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--name", default="guest")
    p.add_argument("host_dump")
    p.add_argument("guest_dump")
    try:
        args = p.parse_args(argv)
    except SystemExit:
        return 2
    try:
        host_text = Path(args.host_dump).read_text()
        guest_text = Path(args.guest_dump).read_text()
        windows, differing, largest = compare(host_text, guest_text)
    except (OSError, ValueError) as e:
        print(f"{args.name}: {e}", file=sys.stderr)
        return 2
    except Differs as e:
        print(f"FAIL {args.name}: against the host dump, {e}")
        return 1
    if differing == 0:
        print(f"{args.name}: identical to the host dump")
    else:
        print(f"{args.name}: against the host dump, {differing} of {windows} lines differ, in score "
              f"columns only; largest host-to-guest score difference {largest:.1e} (limit {SCORE_LIMIT:g})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
