"""Splice whole trials of one converted recording into a replay file for `emg-resmgr`.

The replay is a curated sequence for the demo: trials picked by gesture and trial number
and laid end to end. Every place where two trials meet is a discontinuity in the signal
(a join). The output is three files:

    <out>.emg     the samples (ml/emg_format.py)
    <out>.joins   one sample offset per line, each a join (`emg-resmgr -j`)
    <out>.json    where every segment came from, and what the file is not

No trial may be used twice. Every segment must be a whole number of 512-sample blocks at
2048 Hz (in general: of the alignment block of the hop schedule), so that a join always
falls on a hop boundary and no hop crosses one. Session 3 is never read.

Usage:
    python ml/make_replay.py --source data/processed/emg/s2_p18 --out data/sample/replay_p18 \
        --sequence 17:1,15:1,16:1,17:2 --selection "why this participant was chosen"
"""

import argparse
import json
import math
import os

import numpy as np

from emg_format import read_emg, write_emg
from features import HOP_MS

DEFAULT_SEQUENCE = "17:1,15:1,16:1,17:2"   # GRABMyo gesture:trial: rest, hand open, hand close, rest

LIMITS = (
    "Curated demo sequence: whole trials picked by gesture and laid end to end, then looped. "
    "It is not naturally continuous EMG and not evidence of it. Every join, and the wrap from "
    "the end of the file back to its start, is a discontinuity; windows that would cross one "
    "must be excluded. The file is separate from the untouched accuracy evaluation and is not "
    "part of it."
)


class InvalidReplay(ValueError):
    """The sequence cannot be spliced as asked."""


def align_samples(sample_rate_hz: int) -> int:
    """Shortest run of samples that is a whole number of hops from any hop boundary."""
    per_hop_num = sample_rate_hz * HOP_MS
    return per_hop_num // math.gcd(per_hop_num, 1000)


def parse_sequence(text: str) -> list:
    """'17:1,15:1' -> [(17, 1), (15, 1)]"""
    out = []
    for item in text.split(","):
        gesture, sep, trial = item.strip().partition(":")
        if not sep or not gesture.isdigit() or not trial.isdigit():
            raise InvalidReplay(f"sequence item {item!r} is not gesture:trial")
        out.append((int(gesture), int(trial)))
    if not out:
        raise InvalidReplay("empty sequence")
    return out


def make_replay(source_stem, out_stem, sequence, selection="") -> dict:
    """Write <out_stem>.emg, .joins and .json from <source_stem>.emg and .json.
    Returns the sidecar. Raises InvalidReplay and writes nothing if the sequence is unusable."""
    with open(source_stem + ".json") as f:
        meta = json.load(f)
    if meta["session"] == 3:
        raise InvalidReplay("session 3 is never read")
    header, samples = read_emg(source_stem + ".emg")
    if header.n_samples != meta["n_samples"] or header.sample_rate_hz != meta["sample_rate_hz"]:
        raise InvalidReplay(f"{source_stem}: the sidecar does not describe the .emg file")
    if len(set(sequence)) != len(sequence):
        raise InvalidReplay("a trial is used twice")
    align = align_samples(header.sample_rate_hz)
    by_key = {(s["gesture"], s["trial"]): s for s in meta["segments"]}

    parts, segments, joins, at = [], [], [], 0
    for gesture, trial in sequence:
        seg = by_key.get((gesture, trial))
        if seg is None:
            raise InvalidReplay(f"no gesture {gesture} trial {trial} in {source_stem}.json")
        n = seg["n_samples"]
        if n == 0 or n % align != 0:
            raise InvalidReplay(f"{seg['source']}: {n} samples is not a multiple of {align}; "
                                f"a join would fall inside a hop")
        if seg["start"] + n > header.n_samples:
            raise InvalidReplay(f"{seg['source']}: runs past the end of {source_stem}.emg")
        parts.append(samples[seg["start"] : seg["start"] + n])
        if at:
            joins.append(at)
        segments.append({
            "label": meta["gesture_names"][str(gesture)],
            "gesture": gesture,
            "trial": trial,
            "source": seg["source"],
            "source_file": meta["file"],
            "source_start": seg["start"],
            "replay_start": at,
            "n_samples": n,
            "duration_s": n / header.sample_rate_hz,
        })
        at += n

    name = os.path.basename(out_stem)
    sidecar = {
        "file": name + ".emg",
        "joins_file": name + ".joins",
        "dataset": meta["dataset"],
        "session": meta["session"],
        "participant": meta["participant"],
        "channels": meta["channels"],
        "sample_rate_hz": header.sample_rate_hz,
        "scale_mv": header.scale_mv,
        "n_samples": at,
        "duration_s": at / header.sample_rate_hz,
        "segments": segments,
        "joins": joins,
        "note": LIMITS,
        "selection": selection,
    }
    os.makedirs(os.path.dirname(out_stem) or ".", exist_ok=True)
    # The data file last, so a sidecar never points at a missing or partial file.
    tmp = out_stem + ".emg.tmp"
    write_emg(tmp, np.ascontiguousarray(np.concatenate(parts)), header.sample_rate_hz, header.scale_mv)
    with open(out_stem + ".joins", "w") as f:
        f.write("".join(f"{j}\n" for j in joins))
    with open(out_stem + ".json", "w") as f:
        json.dump(sidecar, f, indent=1, ensure_ascii=False)
        f.write("\n")
    os.replace(tmp, out_stem + ".emg")
    return sidecar


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--source", required=True, help="converted recording without extension, e.g. data/processed/emg/s2_p18")
    ap.add_argument("--out", required=True, help="output without extension, e.g. data/sample/replay_p18")
    ap.add_argument("--sequence", default=DEFAULT_SEQUENCE, help="gesture:trial, comma separated")
    ap.add_argument("--selection", default="", help="why this recording was chosen; copied into the sidecar")
    args = ap.parse_args()
    sidecar = make_replay(args.source, args.out, parse_sequence(args.sequence), args.selection)
    print(f"{sidecar['file']}: {len(sidecar['segments'])} segments, {sidecar['n_samples']} samples, "
          f"{sidecar['duration_s']:.1f} s, joins at {sidecar['joins']}")


if __name__ == "__main__":
    main()
