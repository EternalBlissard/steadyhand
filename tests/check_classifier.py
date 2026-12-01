#!/usr/bin/env python3
"""Check one `.windows` file written by classifier/main.cpp against the rules for its windows.

    check_classifier.py [--sent <file>.sent] [--flat-range A:B]... [--min-overruns N]
                        [--min-segments N] [--rate HZ] <file.windows>

Lines of the file:
    O openHead openNs
    G hop reason                      reason: overrun or segment
    W firstHop lastHop firstSample nSamples sourceIndex status class confidence seq ageUs
                                      status: sent or flat (then class, confidence, seq are `-`)

Rules (b(k) = floor(k * rate * 50 / 1000)):
  1. The first line is `O`. Hop numbers only rise: every `W` ends after the one before, every
     `G` hop lies after the last hop of every earlier `W`.
  2. Every `W` covers four contiguous hops on the schedule: lastHop = firstHop + 3,
     firstSample = b(firstHop - 1), nSamples = b(lastHop) - b(firstHop - 1).
  3. No window from before the open: after an `O`, every `W` has firstSample >= that openHead.
  4. One window per hop: a `W` that directly follows a `W` starts one hop later.
  5. No `W` spans a `G` hop. `segment`: later windows start at that hop or after it; the next
     window, if no other `G` or `O` comes first, starts exactly there (three hops without a
     window), and a `W` directly before it ends at the hop before. `overrun`: later windows
     start after that hop, and the next line is an `O` (the device was opened again).
  6. `sent` lines carry seq 1, 2, 3, ... without a hole, a class and a Q15 confidence; `flat`
     lines carry none of the three.
  7. A `flat` line is allowed only for a window whose source range lies inside one --flat-range
     (file positions, end exclusive), and every window inside one must be `flat`. Without
     --flat-range no `flat` line is accepted.
  8. With --sent: the `S` lines of that file are the seq numbers of the `sent` lines, in order.
     The classifier writes `W` before `S` and is killed, so the last `sent` line may have no `S`.
  --min-overruns N, --min-segments N: at least N `G` lines of that reason.

A last line without its newline was cut short by the kill and is ignored.
Prints one line. Exit 0 if every rule holds, 1 otherwise, 2 for unusable arguments.
"""
import argparse
import os
import sys

HOP_MS = 50
HOPS_PER_WINDOW = 4
Q15_MAX = 32767


def boundary(k, rate):
    return (k * rate * HOP_MS) // 1000


class Bad(Exception):
    pass


def complete_lines(path):
    with open(path) as f:
        text = f.read()
    return text.split("\n")[:-1]


def read_sent(path):
    seqs = []
    for no, line in enumerate(complete_lines(path), 1):
        f = line.split()
        if f and f[0] == "S":
            if len(f) != 2 or not f[1].isdigit():
                raise Bad(f"{os.path.basename(path)} line {no}: cannot read '{line}'")
            seqs.append(int(f[1]))
    return seqs


def check(path, rate, flat_ranges, sent_path):
    lines = complete_lines(path)
    if not lines or not lines[0].startswith("O "):
        raise Bad("the first line is not an `O` line")

    open_head = None
    prev = None             # the line before: "O", "G" or "W"
    last_w = None           # (firstHop, lastHop) of the newest W
    floor = 0               # lowest firstHop a later window may have (rule 5)
    exact = None            # the next W must start exactly here (after a segment G)
    g_hop = None            # hop of the newest G
    need_open = None        # line number of an overrun G still waiting for its O
    next_seq = 1
    counts = {"opens": 0, "overrun": 0, "segment": 0, "sent": 0, "flat": 0}
    sent_seqs = []
    first_hop_seen = last_hop_seen = None

    for no, line in enumerate(lines, 1):
        f = line.split()
        kind = f[0] if f else ""
        if need_open is not None and kind != "O":
            raise Bad(f"line {no}: the overrun at line {need_open} is not followed by an `O`")
        try:
            if kind == "O" and len(f) == 3:
                open_head = int(f[1])
                int(f[2])
                counts["opens"] += 1
                need_open = None
                exact = None
            elif kind == "G" and len(f) == 3 and f[2] in ("overrun", "segment"):
                hop = int(f[1])
                if last_w is not None and hop <= last_w[1]:
                    raise Bad(f"line {no}: `G` at hop {hop}, but a window already ended at hop {last_w[1]}")
                if hop < floor:
                    raise Bad(f"line {no}: `G` at hop {hop} lies before an earlier `G`")
                counts[f[2]] += 1
                g_hop = hop
                if f[2] == "segment":
                    if prev == "W" and last_w[1] != hop - 1:
                        raise Bad(f"line {no}: segment start at hop {hop}, but the window before it "
                                  f"ended at hop {last_w[1]}: hops are not contiguous")
                    floor = hop
                    exact = hop
                else:
                    floor = hop + 1
                    exact = None
                    need_open = no
            elif kind == "W" and len(f) == 11 and f[6] in ("sent", "flat"):
                first, last, first_sample, n_samples, source = (int(x) for x in f[1:6])
                int(f[10])
                if last != first + HOPS_PER_WINDOW - 1:
                    raise Bad(f"line {no}: window of hops {first}..{last} is not four contiguous hops")
                want_first = boundary(first - 1, rate)
                want_n = boundary(last, rate) - want_first
                if first_sample != want_first:
                    raise Bad(f"line {no}: firstSample {first_sample}, expected b({first - 1}) = {want_first}")
                if n_samples != want_n:
                    raise Bad(f"line {no}: {n_samples} samples, expected {want_n}")
                if first_sample < open_head:
                    raise Bad(f"line {no}: window starts at sample {first_sample}, before the head "
                              f"at the open ({open_head})")
                if last_w is not None and last <= last_w[1]:
                    raise Bad(f"line {no}: window ends at hop {last}, not after the one before ({last_w[1]})")
                if first < floor:
                    raise Bad(f"line {no}: window of hops {first}..{last} spans the `G` hop {g_hop}")
                if exact is not None and first != exact:
                    raise Bad(f"line {no}: the first window after the segment start at hop {exact} "
                              f"starts at hop {first}")
                if prev == "W" and first != last_w[0] + 1:
                    raise Bad(f"line {no}: window starts at hop {first} after one that started at hop "
                              f"{last_w[0]}: hops are not contiguous")
                exact = None
                inside = any(a <= source and source + n_samples <= b for a, b in flat_ranges)
                if f[6] == "sent":
                    gesture, confidence, seq = int(f[7]), int(f[8]), int(f[9])
                    if gesture < 0 or not 0 <= confidence <= Q15_MAX:
                        raise Bad(f"line {no}: class {gesture}, confidence {confidence}")
                    if seq != next_seq:
                        raise Bad(f"line {no}: seq {seq}, expected {next_seq}")
                    if inside:
                        raise Bad(f"line {no}: window at source {source}..{source + n_samples} lies inside a "
                                  f"flat range and was sent")
                    next_seq += 1
                    sent_seqs.append(seq)
                    counts["sent"] += 1
                else:
                    if f[7:10] != ["-", "-", "-"]:
                        raise Bad(f"line {no}: a `flat` line carries class, confidence or seq")
                    if not inside:
                        raise Bad(f"line {no}: `flat` window at source {source}..{source + n_samples} is "
                                  f"not inside a flat range")
                    counts["flat"] += 1
                last_w = (first, last)
                first_hop_seen = first if first_hop_seen is None else first_hop_seen
                last_hop_seen = last
            else:
                raise ValueError
        except (ValueError, IndexError):
            raise Bad(f"line {no}: cannot read '{line}'") from None
        prev = kind

    if sent_path is not None:
        seqs = read_sent(sent_path)
        if seqs != sent_seqs and seqs != sent_seqs[:-1]:
            raise Bad(f"{os.path.basename(sent_path)} has {len(seqs)} `S` line(s)"
                      f"{f', the last seq {seqs[-1]}' if seqs else ''}; the windows file has "
                      f"{len(sent_seqs)} `sent` line(s): they are not the same sends")
    counts["first"], counts["last"] = first_hop_seen, last_hop_seen
    return counts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("windows")
    ap.add_argument("--sent")
    ap.add_argument("--flat-range", action="append", default=[])
    ap.add_argument("--min-overruns", type=int, default=0)
    ap.add_argument("--min-segments", type=int, default=0)
    ap.add_argument("--rate", type=int, default=2048)
    args = ap.parse_args()
    name = os.path.basename(args.windows)
    try:
        ranges = []
        for r in args.flat_range:
            a, _, b = r.partition(":")
            ranges.append((int(a), int(b)))
    except ValueError:
        print(f"windows BAD  {name}: --flat-range needs A:B")
        return 2
    try:
        c = check(args.windows, args.rate, ranges, args.sent)
        if c["overrun"] < args.min_overruns:
            raise Bad(f"{c['overrun']} overrun gap(s), at least {args.min_overruns} expected")
        if c["segment"] < args.min_segments:
            raise Bad(f"{c['segment']} segment start(s), at least {args.min_segments} expected")
    except OSError as e:
        print(f"windows BAD  {name}: {e}")
        return 2
    except Bad as e:
        print(f"windows BAD  {name}: {e}")
        return 1
    span = f"hops {c['first']}..{c['last']}" if c["first"] is not None else "no window"
    print(f"windows OK   {name}: {c['sent']} sent, {c['flat']} flat, {span}, {c['opens']} open(s), "
          f"{c['overrun']} overrun gap(s), {c['segment']} segment start(s)"
          f"{', sends match the .sent record' if args.sent else ''}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
