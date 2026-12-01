#!/usr/bin/env python3
"""Check that every window in one `.windows` file of classifier/main.cpp is a window training
would have cut from the same trial of the replay, and that its class is Python's.

    check_classifier_windows.py --emg <file.emg> --sidecar <file.json> [--header <model.h>]
                                [--require-wrap] [--require-rewind] <file.windows>

The line format is the one tests/check_classifier.py documents and checks; this script reads
the `G` and `W` lines only. The sidecar is the `.json` ml/make_replay.py writes next to the
replay: its `segments` (`replay_start`, `n_samples`) are the trials. For every `W` line, with
s = sourceIndex and n = nSamples:
  1. s lies in exactly one segment and s + n does not pass its end: no window crosses a join
     or the end of the file.
  2. (s - replay_start, s - replay_start + n) is an entry of
     `features.window_bounds(segment n_samples, rate)`: the training schedule of that trial.
  3. `sent` lines: the class (the model's class, not the last column, the gesture sent: that
     one is tests/check_classifier.py's rule 9) is the argmax of `check_model_parity.reference_scores()` on
     `features.window_features()` of samples [s, s + n). A different class while Python's two
     largest scores are within 2 x SCORE_LIMIT is counted as a tie and printed, not failed.
     `flat` lines: rules 1 and 2 only.
  4. A `G ... segment` whose next `W` has source 0 is a wrap if that window's firstSample is
     a multiple of the file length, a rewind otherwise. A rewind's firstSample must be a
     multiple of alignSamples(rate) (512 at 2048 Hz).
     --require-wrap, --require-rewind: at least one of that kind.

The confidence difference in the output is in Q15 counts against trunc(score x 32767) of the
class sent; it is information, not a rule.

A last line without its newline was cut short by the kill and is ignored.
Prints one line. Exit 0 if every rule holds, 1 otherwise, 2 for unusable arguments.
"""
import argparse
import json
import math
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import check_model_parity  # noqa: E402  (puts ml/ on the path)
from check_classifier import HOP_MS, Q15_MAX, Bad, complete_lines  # noqa: E402

import export_model  # noqa: E402
import features  # noqa: E402
from emg_format import read_emg  # noqa: E402

TIE_LIMIT = 2 * check_model_parity.SCORE_LIMIT


def align_samples(rate):
    """As alignSamples() in common/emg_stream.h."""
    return rate * HOP_MS // math.gcd(rate * HOP_MS, 1000)


def check(path, samples, rate, segments, model):
    """Returns the counts; raises Bad with the first rule broken."""
    length = len(samples)
    align = align_samples(rate)
    bounds = {n: set(features.window_bounds(n, rate)) for _start, n in segments}
    c = {"windows": 0, "classes": 0, "ties": [], "after_wrap": 0, "after_rewind": 0, "wraps": 0, "rewinds": 0,
         "confidence": 0}
    after_segment = False   # the line before was `G ... segment`
    for no, line in enumerate(complete_lines(path), 1):
        f = line.split()
        if not f or f[0] != "W":
            after_segment = len(f) == 3 and f[0] == "G" and f[2] == "segment"
            continue
        try:
            if len(f) != 12 or f[6] not in ("sent", "flat"):
                raise ValueError
            first_sample, n, s = int(f[3]), int(f[4]), int(f[5])
            gesture, confidence = (int(f[7]), int(f[8])) if f[6] == "sent" else (None, None)
        except ValueError:
            raise Bad(f"line {no}: cannot read '{line}'") from None

        # 1. One trial, and inside it.
        inside = [(a, m) for a, m in segments if a <= s < a + m]
        if len(inside) != 1:
            raise Bad(f"line {no}: source {s} lies in {len(inside)} segments of the sidecar")
        start, seg_n = inside[0]
        if s + n > start + seg_n:
            what = "the end of the file" if start + seg_n == length else f"the join at {start + seg_n}"
            raise Bad(f"line {no}: window at source {s}..{s + n} crosses {what}")
        # 2. On the training schedule of that trial.
        if (s - start, s - start + n) not in bounds[seg_n]:
            raise Bad(f"line {no}: window at source {s}..{s + n} ({s - start}..{s - start + n} of the trial that "
                      f"starts at {start}) is not a training window of that trial")
        # 4. Wrap or rewind.
        if after_segment and s == 0 and first_sample > 0:
            if first_sample % length == 0:
                c["wraps"] += 1
            elif first_sample % align != 0:
                raise Bad(f"line {no}: the rewind shows at global sample {first_sample}, not a multiple of {align}")
            else:
                c["rewinds"] += 1
        after_segment = False
        c["after_wrap"] += c["wraps"] > 0
        c["after_rewind"] += c["rewinds"] > 0
        c["windows"] += 1
        # 3. The class.
        if gesture is not None:
            ref = check_model_parity.reference_scores(model, features.window_features(samples[s:s + n]))
            want = int(np.argmax(ref))
            if gesture != want:
                top = np.sort(ref.astype(np.float64))[-2:]
                if not 0 <= gesture < len(ref) or top[1] - top[0] > TIE_LIMIT:
                    raise Bad(f"line {no}: class {gesture} for the window at source {s}..{s + n}, Python gives "
                              f"{want} (scores {' '.join(f'{v:.6f}' for v in ref)})")
                c["ties"].append(f"line {no}: {gesture} for {want}")
            c["classes"] += 1
            c["confidence"] = max(c["confidence"], abs(confidence - int(float(ref[gesture]) * Q15_MAX)))
    return c


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--emg", required=True)
    ap.add_argument("--sidecar", required=True)
    ap.add_argument("--header", default=str(check_model_parity.HEADER))
    ap.add_argument("--require-wrap", action="store_true")
    ap.add_argument("--require-rewind", action="store_true")
    ap.add_argument("windows")
    try:
        args = ap.parse_args(argv)
    except SystemExit:
        return 2
    name = os.path.basename(args.windows)
    try:
        header, samples = read_emg(args.emg)
        with open(args.sidecar) as f:
            sidecar = json.load(f)
        segments = [(int(s["replay_start"]), int(s["n_samples"])) for s in sidecar["segments"]]
        if int(sidecar["n_samples"]) != len(samples) or int(sidecar["sample_rate_hz"]) != header.sample_rate_hz:
            raise ValueError(f"{args.sidecar} does not describe {args.emg} (length or rate differs)")
        model = export_model.read_header(args.header)
        open(args.windows).close()
    except (OSError, ValueError, KeyError, TypeError) as e:
        print(f"schedule BAD  {name}: {e}")
        return 2
    try:
        c = check(args.windows, samples, header.sample_rate_hz, segments, model)
        if args.require_wrap and c["wraps"] == 0:
            raise Bad("no window at source 0 after a wrap, one expected")
        if args.require_rewind and c["rewinds"] == 0:
            raise Bad("no window at source 0 after a rewind, one expected")
    except Bad as e:
        print(f"schedule BAD  {name}: {e}")
        return 1
    ties = f"{len(c['ties'])} ties" + (f": {'; '.join(c['ties'])}" if c["ties"] else "")
    print(f"schedule OK   {name}: {c['windows']} windows on the training schedule of their trial, none crosses a "
          f"join, {c['classes']} classes equal Python's ({ties}); {c['after_wrap']} after a wrap, "
          f"{c['after_rewind']} after a rewind; largest confidence difference {c['confidence']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
