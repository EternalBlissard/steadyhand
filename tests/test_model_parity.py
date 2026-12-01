"""The exported model (`common/model.h`) and the C++ feature and model code against Python.

`build/model_parity_test --dump` computes, for every window of a replay file, the features
(`classifier/features.h`) and the scores (`classifier/model_eval.h`). The reference here is
`features.window_features()`, `train.preprocess()` and a float32 forward pass with softmax in
numpy, on the arrays read back from the header. torch is not imported.

Order of the comparison: the windows are the same samples (bounds and CRC-32), then the
features, then the scores and the class.

Score tolerance. Features are float64 and the model float32 on both sides; the two differ in
the order of the float32 sums (numpy matmul against a plain loop) and in exp(). SCORE_LIMIT
is what the tests enforce on every score of every window. MEASURED_SCORE_GAP is the largest
difference seen on the 388 windows of the committed replay file (x86-64 host, g++ -O2,
numpy 2.0.2): 1.2e-7, one float32 step just below 1.0. On the synthetic noise windows below,
which lie far outside the training data and give large logits, the largest difference seen is
MEASURED_NOISE_GAP. Both are records, not limits. One Q15 confidence step is 3.05e-5.

`make model-parity` builds the binary; `make test-host` does that before pytest.
"""
import json
import os
import subprocess
import sys
import zlib
from pathlib import Path

import numpy as np
import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

import export_model  # noqa: E402
import features  # noqa: E402
import train  # noqa: E402
from emg_format import read_emg, write_emg  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BINARY = ROOT / "build" / "model_parity_test"
HEADER = ROOT / "common" / "model.h"
REPLAY = ROOT / "data" / "sample" / "replay_p18.emg"
REPLAY_META = ROOT / "data" / "sample" / "replay_p18.json"

SCORE_LIMIT = 1e-5
MEASURED_SCORE_GAP = 1.2e-7
MEASURED_NOISE_GAP = 2.9e-6
AMPLITUDE_RTOL = 1e-9         # RMS, MAV, waveform length
COUNT_COLUMNS = [i for i in range(40) if features.FEATURE_NAMES[i % 5] in ("zc", "ssc")]
AMPLITUDE_COLUMNS = [i for i in range(40) if i not in COUNT_COLUMNS]


@pytest.fixture(scope="module")
def model():
    return export_model.read_header(HEADER)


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


def dump(path, segment):
    if not BINARY.exists():
        pytest.fail(f"{BINARY} is missing: run `make model-parity` first")
    r = subprocess.run([str(BINARY), "--dump", str(path), str(segment)],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    rows = []
    for line in r.stdout.splitlines():
        t = line.split()
        if t[0] != "window":
            continue
        assert len(t) == 5 + 40 + 6 + 1
        rows.append({
            "segment": int(t[1]), "start": int(t[2]), "end": int(t[3]), "crc": int(t[4]),
            "features": np.array([float(v) for v in t[5:45]]),
            "scores": np.array([float(v) for v in t[45:51]], dtype=np.float32),
            "class": int(t[51]),
        })
    return rows


def compare(model, path, segment_starts, segment):
    """Every window of the file, C++ against Python. Returns (windows, largest score gap)."""
    header, samples = read_emg(path)
    rows = dump(path, segment)
    bounds = features.window_bounds(segment, header.sample_rate_hz)
    want = [(s, a, b) for s in range(len(segment_starts)) for a, b in bounds]

    # 1. The same samples.
    assert [(r["segment"], r["start"], r["end"]) for r in rows] == want
    for r in rows:
        first = segment_starts[r["segment"]]
        window = samples[first + r["start"] : first + r["end"]]
        assert zlib.crc32(np.ascontiguousarray(window, dtype="<i2").tobytes()) == r["crc"], r
        r["window"] = window

    # 2. The same features.
    for r in rows:
        ref = features.window_features(r["window"])
        n = r["end"] - r["start"]
        where = (r["segment"], r["start"], r["end"])
        assert ref.shape == (40,)
        # Counts are integers over the window length: equal exactly, as counts and as values.
        assert np.array_equal(np.rint(r["features"][COUNT_COLUMNS] * n),
                              np.rint(ref[COUNT_COLUMNS] * n)), where
        assert np.array_equal(r["features"][COUNT_COLUMNS], ref[COUNT_COLUMNS]), where
        np.testing.assert_allclose(r["features"][AMPLITUDE_COLUMNS], ref[AMPLITUDE_COLUMNS],
                                   rtol=AMPLITUDE_RTOL, atol=0, err_msg=str(where))
        r["ref_features"] = ref

    # 3. The same scores and class.
    gap = 0.0
    for r in rows:
        where = (r["segment"], r["start"], r["end"])
        ref = reference_scores(model, r["ref_features"])
        d = float(np.max(np.abs(r["scores"].astype(np.float64) - ref.astype(np.float64))))
        assert d <= SCORE_LIMIT, (where, d)
        assert r["class"] == int(np.argmax(ref)), where
        assert r["class"] == int(np.argmax(r["scores"])), where
        gap = max(gap, d)
    return rows, gap


def test_header_states_what_was_decided(model):
    assert model["kParticipant"] == 18
    assert model["kTrainSession"] == 1
    assert model["kChannels"] == 8 and model["kFeaturesPerChannel"] == 5
    assert model["kFeatures"] == 40 and model["kMean"].shape == (40,) == model["kStd"].shape
    assert model["kFeatureNames"] == ["rms", "mav", "zc", "wl", "ssc"]
    assert model["kLogFeature"] == [True, True, False, True, False]
    assert model["kClasses"] == 6
    assert model["kClassNames"] == list(train.GESTURES)
    assert model["kClassNames"][-1] == "wrist extension" and model["kClassGrabmyo"][-1] == 11
    assert model["kW1"].shape == (64, 40) and model["kW2"].shape == (32, 64)
    assert model["kW3"].shape == (6, 32)
    assert sum(model[k].size for k in export_model.WEIGHT_ORDER) == 4902
    assert all(model[k].dtype == np.float32 for k in export_model.WEIGHT_ORDER)
    assert model["kMean"].dtype == np.float64 and model["kStd"].dtype == np.float64
    assert model["kWeightsSha256"] == export_model.weights_sha256(model)


def test_feature_order_is_channel_major(model):
    # Signal on channel 3 only: its five features are the only ones that are not zero.
    w = np.zeros((409, 8), dtype=np.int16)
    w[:, 3] = np.where(np.arange(409) % 2 == 0, 300, -300)
    f = features.window_features(w)
    assert np.flatnonzero(f).tolist() == [15, 16, 17, 18, 19]
    cols = train.log_columns(40).tolist()
    assert cols == [i for i in range(40) if model["kLogFeature"][i % 5]]


def check(path):
    return subprocess.run([sys.executable, str(ROOT / "ml" / "export_model.py"), "--check",
                           "--header", str(path)], capture_output=True, text=True)


def test_check_accepts_the_committed_header():
    r = check(HEADER)
    assert r.returncode == 0, r.stdout + r.stderr


def test_check_rejects_one_changed_weight_digit(tmp_path):
    text = HEADER.read_text()
    at = text.index("kW1 = {")
    digit = at + text[at:].index(".") + 3            # a digit of the first weight
    changed = text[:digit] + ("1" if text[digit] != "1" else "2") + text[digit + 1 :]
    assert changed != text and len(changed) == len(text)
    copy = tmp_path / "model.h"
    copy.write_text(changed)
    r = check(copy)
    assert r.returncode == 1
    assert "kWeightsSha256" in r.stdout


@pytest.mark.parametrize("old,new,word", [
    ("kTrainSession = 1;", "kTrainSession = 3;", "kTrainSession"),
    ('"wrist extension"', '"lateral"', "kClassNames"),
    ("kDeadband = 20;", "kDeadband = 19;", "kDeadband"),
    ("std::array<float, 2560> kW1", "std::array<float, 2561> kW1", "kW1 declared size"),
])
def test_check_rejects_a_header_that_disagrees_with_the_python_side(tmp_path, old, new, word):
    text = HEADER.read_text()
    assert text.count(old) == 1
    copy = tmp_path / "model.h"
    copy.write_text(text.replace(old, new))
    r = check(copy)
    assert r.returncode == 1
    assert word in r.stdout


def test_check_rejects_a_missing_header(tmp_path):
    assert check(tmp_path / "nothing.h").returncode == 1


def test_replay_file_gives_the_same_features_scores_and_class(model):
    meta = json.loads(REPLAY_META.read_text())
    assert meta["participant"] == model["kParticipant"]
    assert meta["session"] in (1, 2) and meta["session"] != model["kTrainSession"]
    lengths = {s["n_samples"] for s in meta["segments"]}
    assert lengths == {10240}
    starts = [s["replay_start"] for s in meta["segments"]]
    rows, gap = compare(model, REPLAY, starts, 10240)
    assert len(rows) == 388
    assert {r["end"] - r["start"] for r in rows} == {409, 410}
    print(f"largest score difference on {len(rows)} windows: {gap:.3e}")
    assert gap <= SCORE_LIMIT and MEASURED_SCORE_GAP <= SCORE_LIMIT <= 1e-5


def test_replay_classes_follow_the_labels(model):
    # Not an accuracy claim (the figure is in the header, from the training run): a guard
    # that classes are not permuted. Most windows of a trial get the trial's label.
    meta = json.loads(REPLAY_META.read_text())
    rows = dump(REPLAY, 10240)
    for i, seg in enumerate(meta["segments"]):
        want = model["kClassGrabmyo"].index(seg["gesture"])
        got = [r["class"] for r in rows if r["segment"] == i]
        assert len(got) == 97
        assert sum(c == want for c in got) > 0.8 * len(got), (seg["label"], got)


@pytest.mark.parametrize("seed,amplitude", [(1, 30), (2, 400), (3, 32767)])
def test_synthetic_windows_agree(model, tmp_path, seed, amplitude):
    # Noise around the deadband, at a working level and at full scale: the count features and
    # the windows of 409 and 410 samples are exercised away from the recorded data.
    rng = np.random.default_rng(seed)
    samples = rng.integers(-amplitude, amplitude + 1, size=(2 * 2048, 8)).astype(np.int16)
    path = tmp_path / "noise.emg"
    write_emg(path, samples, 2048, 5e-4)
    rows, gap = compare(model, path, [0, 2048], 2048)
    assert len(rows) == 2 * 17
    print(f"largest score difference, amplitude {amplitude}: {gap:.3e}")
