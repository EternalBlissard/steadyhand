#!/usr/bin/env python3
"""Check one `model_parity_test --dump` output against the Python reference.

    check_model_parity.py --emg <file.emg> --segment <n> [--expect-windows <n>]
                          [--header <model.h>] [--name <label>] <dump.txt>
    check_model_parity.py --write-noise <file.emg> --noise <case>

The dump may come from the host binary or from the one built for QNX and run in the guest
(qnx/run-model-parity.sh). The reference is `features.window_features()`,
`train.preprocess()` and a float32 forward pass with softmax in numpy, on the arrays read
back from `common/model.h`. torch is not imported.

Order of the comparison, for every window of every segment (segment i starts at frame
i * <n>, as the binary takes it):
  1. the same samples: start and end from `features.window_bounds()`, CRC-32 of the bytes;
  2. the same features: zero crossings and slope sign changes equal exactly; RMS, MAV and
     waveform length within AMPLITUDE_RTOL relative;
  3. the same scores and class: every score within SCORE_LIMIT, the class equal to the
     reference's argmax and to the dump's own.

Prints one line. Exit 0 if every window agrees, 1 otherwise (the line starts with FAIL and
names the window), 2 for unusable arguments.

--write-noise writes a noise file of the guest stage, 2 x 2048 frames, 8 channels, 2048 Hz:
`working` is seed 2, amplitude 400 (of the synthetic cases the one with the largest score
difference on the host, 2.9e-6); `full-scale` is seed 3, amplitude 32767 (the int16 range;
the scores saturate, so its score difference is near zero and it tests the features).
"""
import argparse
import os
import sys
import zlib
from pathlib import Path

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

import export_model  # noqa: E402
import features  # noqa: E402
import train  # noqa: E402
from emg_format import read_emg, write_emg  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
HEADER = ROOT / "common" / "model.h"

SCORE_LIMIT = 1e-5
AMPLITUDE_RTOL = 1e-9         # RMS, MAV, waveform length
COUNT_COLUMNS = [i for i in range(40) if features.FEATURE_NAMES[i % 5] in ("zc", "ssc")]
AMPLITUDE_COLUMNS = [i for i in range(40) if i not in COUNT_COLUMNS]

NOISE_CASES = {"working": (2, 400), "full-scale": (3, 32767)}   # name: (seed, amplitude)
NOISE_SEGMENT = 2048
NOISE_SEGMENTS = 2
NOISE_RATE = 2048


def noise_samples(seed, amplitude, n_frames):
    rng = np.random.default_rng(seed)
    return rng.integers(-amplitude, amplitude + 1, size=(n_frames, 8)).astype(np.int16)


def reference_scores(model, feats):
    """float32 forward pass and softmax on one feature vector (float64, shape (40,))."""
    x = train.preprocess(feats[None, :], model["kMean"], model["kStd"])[0]
    assert x.dtype == np.float32
    h = np.maximum(model["kW1"] @ x + model["kB1"], np.float32(0))
    h = np.maximum(model["kW2"] @ h + model["kB2"], np.float32(0))
    z = model["kW3"] @ h + model["kB3"]
    e = np.exp(z - z.max())
    p = e / e.sum()
    assert p.dtype == np.float32
    return p


def parse_dump(text):
    """The `window` lines of a --dump output, as a list of dicts."""
    rows = []
    for number, line in enumerate(text.splitlines(), 1):
        t = line.split()
        if not t or t[0] != "window":
            continue
        assert len(t) == 5 + 40 + 6 + 1, f"dump line {number}: {len(t)} fields, 52 expected"
        rows.append({
            "segment": int(t[1]), "start": int(t[2]), "end": int(t[3]), "crc": int(t[4]),
            "features": np.array([float(v) for v in t[5:45]]),
            "scores": np.array([float(v) for v in t[45:51]], dtype=np.float32),
            "class": int(t[51]),
        })
    return rows


def compare_rows(model, rows, samples, sample_rate_hz, segment_starts, segment):
    """Every window of the dump against Python. Returns the largest score gap.

    Raises AssertionError at the first difference; the message names the window as
    (segment, start, end)."""
    bounds = features.window_bounds(segment, sample_rate_hz)
    want = [(s, a, b) for s in range(len(segment_starts)) for a, b in bounds]

    # 1. The same samples.
    got = [(r["segment"], r["start"], r["end"]) for r in rows]
    if got != want:
        at = next((i for i, (g, w) in enumerate(zip(got, want)) if g != w), min(len(got), len(want)))
        g = got[at] if at < len(got) else None
        w = want[at] if at < len(want) else None
        raise AssertionError(f"window {at}: bounds {g}, expected {w} "
                             f"({len(got)} windows in the dump, {len(want)} expected)")
    for r in rows:
        where = (r["segment"], r["start"], r["end"])
        first = segment_starts[r["segment"]]
        window = samples[first + r["start"] : first + r["end"]]
        crc = zlib.crc32(np.ascontiguousarray(window, dtype="<i2").tobytes())
        assert crc == r["crc"], f"window {where}: CRC-32 {r['crc']}, expected {crc}"
        r["window"] = window

    # 2. The same features.
    for r in rows:
        ref = features.window_features(r["window"])
        n = r["end"] - r["start"]
        where = (r["segment"], r["start"], r["end"])
        assert ref.shape == (40,)
        # Counts are integers over the window length: equal exactly, as counts and as values.
        assert np.array_equal(np.rint(r["features"][COUNT_COLUMNS] * n),
                              np.rint(ref[COUNT_COLUMNS] * n)), f"window {where}: count features differ"
        assert np.array_equal(r["features"][COUNT_COLUMNS], ref[COUNT_COLUMNS]), \
            f"window {where}: count features differ as values"
        np.testing.assert_allclose(r["features"][AMPLITUDE_COLUMNS], ref[AMPLITUDE_COLUMNS],
                                   rtol=AMPLITUDE_RTOL, atol=0,
                                   err_msg=f"window {where}: amplitude features differ")
        r["ref_features"] = ref

    # 3. The same scores and class.
    gap = 0.0
    for r in rows:
        where = (r["segment"], r["start"], r["end"])
        ref = reference_scores(model, r["ref_features"])
        d = float(np.max(np.abs(r["scores"].astype(np.float64) - ref.astype(np.float64))))
        assert d <= SCORE_LIMIT, f"window {where}: score difference {d:.3e} above {SCORE_LIMIT:g}"
        assert r["class"] == int(np.argmax(ref)), \
            f"window {where}: class {r['class']}, Python gives {int(np.argmax(ref))}"
        assert r["class"] == int(np.argmax(r["scores"])), \
            f"window {where}: class {r['class']} is not the dump's largest score"
        gap = max(gap, d)
    return gap


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--emg")
    p.add_argument("--segment", type=int)
    p.add_argument("--expect-windows", type=int)
    p.add_argument("--header", default=str(HEADER))
    p.add_argument("--name")
    p.add_argument("--write-noise", metavar="FILE")
    p.add_argument("--noise", choices=sorted(NOISE_CASES))
    p.add_argument("dump", nargs="?")
    try:
        args = p.parse_args(argv)
    except SystemExit:
        return 2

    if args.write_noise:
        if not args.noise:
            p.print_usage(sys.stderr)
            return 2
        seed, amplitude = NOISE_CASES[args.noise]
        write_emg(args.write_noise, noise_samples(seed, amplitude, NOISE_SEGMENTS * NOISE_SEGMENT),
                  NOISE_RATE, 5e-4)
        return 0
    if not args.emg or not args.segment or args.segment <= 0 or not args.dump:
        p.print_usage(sys.stderr)
        return 2
    name = args.name or Path(args.emg).stem
    try:
        header, samples = read_emg(args.emg)
        text = Path(args.dump).read_text()
        model = export_model.read_header(args.header)
    except (OSError, ValueError) as e:
        print(f"{name}: {e}", file=sys.stderr)
        return 2
    if len(samples) % args.segment != 0:
        print(f"{name}: segment length {args.segment} does not divide {len(samples)} frames", file=sys.stderr)
        return 2
    starts = [i * args.segment for i in range(len(samples) // args.segment)]
    try:
        rows = parse_dump(text)
        if args.expect_windows is not None:
            assert len(rows) == args.expect_windows, \
                f"{len(rows)} windows in the dump, {args.expect_windows} expected"
        gap = compare_rows(model, rows, samples, header.sample_rate_hz, starts, args.segment)
    except AssertionError as e:
        print(f"FAIL {name}: {' '.join(str(e).split())[:400]}")
        return 1
    print(f"{name}: {len(rows)} windows, same samples, features and class; "
          f"largest score difference {gap:.1e} (limit {SCORE_LIMIT:g})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
