#!/usr/bin/env python3
"""Check one `.hops` file written by fixtures/emg_reader.cpp against the rules for /dev/emg.

    check_emg_hops.py --emg <file.emg> [--joins <joins-file>] [--synthetic] [--min-gaps N]
                      [--hops N] [--no-overruns] <file.hops>

Rules (b(k) = floor(k * rate * 50 / 1000), from the rate in the `.emg` header):
  1. First line `O`. Last line `I` (the info devctl) or `K` (the scenario killed the reader).
  2. Every hop: firstSample = b(hop-1) and nSamples = b(hop) - b(hop-1).
  3. The open starts at the live head: with e the first hop whose first sample is at or after
     openHead, the first hop read is e plus the overruns it reports (0 unless the reader
     waited longer than the ring before its first read).
  4. Hop numbers are contiguous except where `overruns` rises, and there the gap equals the rise.
  5. sourceIndex follows the file modulo its length, across gaps too. The one exception is a
     rewind (`W` line): one later hop may instead start at source 0.
  5a. Every hop: firstSample % align == sourceIndex % align, with align the shortest run of
     samples that is a whole number of hops (512 at 2048 Hz). A rewind keeps it, because it
     waits for a hop boundary that is a multiple of align.
  6. Flag kSegmentStart is set exactly on hops whose sourceIndex is 0 or a join; no other
     flag is set; no hop crosses a join or the end of the file.
  7. completedNs never goes back. The `I` line agrees with the `O` line, the header and the hops.
  8. With --synthetic: dataOk on every hop.
  --min-gaps N: at least N gaps. --hops N: exactly N hops. --no-overruns: no hop lost.

Prints one line. Exit 0 if every rule holds, 1 otherwise, 2 for unusable arguments.
"""
import argparse
import math
import os
import struct
import sys

HOP_MS = 50
SEGMENT_START = 1
REWIND_WITHIN = 10  # hops after a `W` line by which the rewind must have shown


def boundary(k, rate):
    return (k * rate * HOP_MS) // 1000


class Bad(Exception):
    pass


def read_emg_header(path):
    with open(path, "rb") as f:
        raw = f.read(32)
    if len(raw) < 32 or raw[:4] != b"SEMG":
        raise Bad(f"{path}: not an .emg file")
    _magic, _version, _channels, rate, _reserved, _scale, n_samples = struct.unpack("<4sHHIIdQ", raw)
    return rate, n_samples


def read_joins(path):
    joins = set()
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                joins.add(int(line))
    return joins


def check(path, rate, length, joins, synthetic=False, min_gaps=0, want_hops=None, no_overruns=False):
    """Returns a one-line summary; raises Bad with the first rule broken."""
    with open(path) as f:
        lines = [ln.split() for ln in f.read().splitlines() if ln.strip()]
    if not lines or lines[0][0] != "O" or len(lines[0]) != 3:
        raise Bad("line 1: no O line")
    open_head = int(lines[0][1])
    if lines[-1][0] not in ("I", "K"):
        raise Bad(f"line {len(lines)}: the file ends without an I or K line")
    starts = joins | {0}
    align = rate * HOP_MS // math.gcd(rate * HOP_MS, 1000)

    hops = []          # (hop, firstSample, nSamples, sourceIndex, flags, overruns, completedNs)
    rewind_at = None   # number of hops read when a rewind was sent and has not shown yet
    rewinds = gaps = dropped = segment_starts = 0
    for no, p in enumerate(lines[1:-1], start=2):
        if p[0] == "W" and len(p) == 1:
            if rewind_at is not None:
                raise Bad(f"line {no}: a second rewind before the first one showed")
            rewind_at = len(hops)
            rewinds += 1
            continue
        if p[0] != "H" or len(p) != 9:
            raise Bad(f"line {no}: not an H or W line")
        hop, first, n, source, flags, overruns, completed, data_ok = (int(x) for x in p[1:])
        if hop < 1 or first != boundary(hop - 1, rate):
            raise Bad(f"line {no}: hop {hop} firstSample {first}, expected b({hop - 1}) = {boundary(hop - 1, rate)}")
        if n != boundary(hop, rate) - first:
            raise Bad(f"line {no}: hop {hop} has {n} samples, expected {boundary(hop, rate) - first}")
        if not hops:
            e = 1
            while boundary(e - 1, rate) < open_head:
                e += 1
            if hop != e + overruns:
                raise Bad(f"line {no}: first hop {hop} with {overruns} overrun(s); the open at head {open_head} "
                          f"starts at hop {e} (first sample {boundary(e - 1, rate)})")
            if overruns:
                gaps += 1
                dropped += overruns
        else:
            p_hop, p_first, _p_n, p_source, _p_flags, p_overruns, p_completed = hops[-1]
            if overruns < p_overruns:
                raise Bad(f"line {no}: overruns went back from {p_overruns} to {overruns}")
            if hop - p_hop - 1 != overruns - p_overruns:
                raise Bad(f"line {no}: hop {p_hop} then {hop} (gap {hop - p_hop - 1}), "
                          f"overruns rose by {overruns - p_overruns}")
            if hop != p_hop + 1:
                gaps += 1
                dropped += hop - p_hop - 1
            if completed < p_completed:
                raise Bad(f"line {no}: completedNs went back")
            follows = (p_source + first - p_first) % length
            if source != follows:
                if rewind_at is None or source != 0:
                    raise Bad(f"line {no}: hop {hop} sourceIndex {source}, expected {follows}")
                rewind_at = None   # this hop is the rewind
            elif rewind_at is not None and hop != p_hop + 1:
                # A gap after a rewind: the restart at 0 was among the lost hops and the
                # position cannot be told from the file's own numbers. Not used by any scenario.
                raise Bad(f"line {no}: hops were lost between a rewind and its first hop; cannot check the source")
        if first % align != source % align:
            raise Bad(f"line {no}: hop {hop} at global sample {first} has sourceIndex {source}: "
                      f"{first % align} and {source % align} modulo {align}, the hop lengths after it "
                      f"are not those of the file")
        if rewind_at is not None and len(hops) - rewind_at >= REWIND_WITHIN:
            raise Bad(f"line {no}: no hop at source 0 within {REWIND_WITHIN} hops after the rewind")
        if source + n > length:
            raise Bad(f"line {no}: hop {hop} runs past the end of the file ({source} + {n} > {length})")
        if any(source < j < source + n for j in joins):
            raise Bad(f"line {no}: hop {hop} crosses a join")
        if flags & ~SEGMENT_START:
            raise Bad(f"line {no}: unknown flag bits {flags}")
        if bool(flags & SEGMENT_START) != (source in starts):
            raise Bad(f"line {no}: hop {hop} at source {source} has flags {flags}; "
                      f"kSegmentStart belongs exactly at 0 and the joins")
        if flags & SEGMENT_START:
            segment_starts += 1
        if synthetic and data_ok != 1:
            raise Bad(f"line {no}: hop {hop}: samples differ from the synthetic pattern")
        hops.append((hop, first, n, source, flags, overruns, completed))

    if not hops:
        raise Bad("no hops")
    last = hops[-1]
    if lines[-1][0] == "I":
        p = lines[-1]
        if len(p) != 8:
            raise Bad(f"line {len(lines)}: malformed I line")
        head, i_open, total, _loops, i_rate = (int(x) for x in p[1:6])
        if i_open != open_head:
            raise Bad(f"I line: openHead {i_open}, the O line said {open_head}")
        if i_rate != rate:
            raise Bad(f"I line: rate {i_rate}, the file says {rate}")
        if head < last[1] + last[2]:
            raise Bad(f"I line: head {head} is before the end of the last hop read")
        if total < last[5]:
            raise Bad(f"I line: total overruns {total} below this open's {last[5]}")
    if dropped != last[5]:
        raise Bad(f"{dropped} hops missing from the numbers, overruns says {last[5]}")
    if gaps < min_gaps:
        raise Bad(f"{gaps} gap(s), at least {min_gaps} expected")
    if want_hops is not None and len(hops) != want_hops:
        raise Bad(f"{len(hops)} hops, {want_hops} expected")
    if no_overruns and last[5] != 0:
        raise Bad(f"{last[5]} overrun(s), none expected")
    end = "" if lines[-1][0] == "I" else ", reader killed"
    rewound = f", {rewinds} rewind(s)" if rewinds else ""
    return (f"{len(hops)} hops {hops[0][0]}..{last[0]}, first at sample {hops[0][1]} for open head {open_head}, "
            f"{gaps} gap(s) = {dropped} overrun(s), {segment_starts} segment start(s){rewound}{end}")


def main():
    ap = argparse.ArgumentParser(description="Check one .hops file from emg_reader.")
    ap.add_argument("--emg", required=True, help="the .emg file that was served (rate and length)")
    ap.add_argument("--joins")
    ap.add_argument("--synthetic", action="store_true")
    ap.add_argument("--min-gaps", type=int, default=0)
    ap.add_argument("--hops", type=int)
    ap.add_argument("--no-overruns", action="store_true")
    ap.add_argument("hops_file")
    args = ap.parse_args()
    name = os.path.basename(args.hops_file)
    try:
        rate, length = read_emg_header(args.emg)
        joins = read_joins(args.joins) if args.joins else set()
        print(f"hops OK   {name}: " + check(args.hops_file, rate, length, joins, args.synthetic, args.min_gaps,
                                           args.hops, args.no_overruns))
    except Bad as e:
        print(f"hops BAD  {name}: {e}")
        return 1
    except (OSError, ValueError) as e:
        print(f"hops BAD  {name}: cannot read: {e}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
