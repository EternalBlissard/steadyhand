"""Round-trip and rejection tests for the GRABMyo to `.emg` converter.

Uses small synthetic WFDB records, so no dataset download is needed.
Run:  python -m pytest tests/test_convert.py
"""

import os
import sys

import numpy as np
import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

import convert  # noqa: E402
from emg_format import HEADER_SIZE, InvalidEmgFile, read_emg  # noqa: E402


def write_trial(folder, stem, rng, amplitude_mv=0.1, n_samples=convert.TRIAL_SAMPLES,
                break_checksum=False):
    """Write one synthetic format-16 trial with a different gain and baseline per signal.
    Returns the physical values in millivolts, shape (n_samples, 32)."""
    counts = rng.integers(-20000, 20000, size=(n_samples, convert.N_SIGNALS)).astype("<i2")
    gains = 20000 / amplitude_mv * rng.uniform(0.6, 1.4, size=convert.N_SIGNALS)
    baselines = rng.integers(-3000, 3000, size=convert.N_SIGNALS)
    counts.tofile(os.path.join(folder, stem + ".dat"))
    sums = counts.astype(np.int64).sum(axis=0) % 65536
    lines = [f"{stem} {convert.N_SIGNALS} {convert.SAMPLE_RATE_HZ} {n_samples}"]
    for i, name in enumerate(convert.SIGNAL_NAMES):
        checksum = int(sums[i]) + (1 if break_checksum and i == 0 else 0)
        lines.append(f"{stem}.dat 16 {float(gains[i])!r}({int(baselines[i])})/mV 16 0 "
                     f"{counts[0, i]} {checksum} 0 {name}")
    with open(os.path.join(folder, stem + ".hea"), "w") as f:
        f.write("\n".join(lines) + "\n")
    return (counts.astype(np.float64) - baselines) / gains


@pytest.fixture
def recording(tmp_path):
    """A full synthetic recording: 17 gestures x 7 trials for session 1, participant 1."""
    rng = np.random.default_rng(0)
    folder = tmp_path / "raw" / "Session1" / "session1_participant1"
    folder.mkdir(parents=True)
    truth = {}
    for trial in range(1, convert.N_TRIALS + 1):
        for gesture in range(1, convert.N_GESTURES + 1):
            stem = convert.trial_stem(1, 1, gesture, trial)
            truth[(gesture, trial)] = write_trial(str(folder), stem, rng)
    return tmp_path, folder, truth


def test_round_trip_matches_source_within_half_a_count(recording):
    tmp_path, _, truth = recording
    out = tmp_path / "out"
    meta = convert.convert_recording(str(tmp_path / "raw"), 1, 1, str(out))
    header, samples = read_emg(out / "s1_p1.emg")

    assert header.n_channels == 8
    assert header.sample_rate_hz == 2048
    assert header.scale_mv == convert.DEFAULT_SCALE_MV
    assert header.n_samples == 119 * convert.TRIAL_SAMPLES == meta["n_samples"]
    assert os.path.getsize(out / "s1_p1.emg") == HEADER_SIZE + header.n_samples * 8 * 2

    assert len(meta["segments"]) == 119
    # Segment order is trial-major and segments tile the file with no gap or overlap.
    assert [(s["trial"], s["gesture"]) for s in meta["segments"][:18]] == \
        [(1, g) for g in range(1, 18)] + [(2, 1)]
    assert [s["start"] for s in meta["segments"]] == \
        [i * convert.TRIAL_SAMPLES for i in range(119)]

    for seg in meta["segments"]:
        got = samples[seg["start"] : seg["start"] + seg["n_samples"]] * header.scale_mv
        want = truth[(seg["gesture"], seg["trial"])][:, :8]  # F1..F8 are the first 8 signals
        assert np.abs(got - want).max() <= header.scale_mv / 2 + 1e-12


def test_channel_selection_uses_names_not_positions(recording):
    tmp_path, _, truth = recording
    out = tmp_path / "out"
    meta = convert.convert_recording(str(tmp_path / "raw"), 1, 1, str(out),
                                     channels=("W1", "F16"))
    header, samples = read_emg(out / "s1_p1.emg")
    seg = meta["segments"][0]
    want = truth[(seg["gesture"], seg["trial"])][:, [17, 15]]  # W1 is signal 17, F16 is 15
    got = samples[: seg["n_samples"]] * header.scale_mv
    assert header.n_channels == 2
    assert np.abs(got - want).max() <= header.scale_mv / 2 + 1e-12


def test_truncated_source_is_rejected_and_writes_nothing(recording):
    tmp_path, folder, _ = recording
    dat = folder / (convert.trial_stem(1, 1, 5, 3) + ".dat")
    with open(dat, "r+b") as f:
        f.truncate(os.path.getsize(dat) - 2)
    out = tmp_path / "out"
    with pytest.raises(convert.InvalidRecording, match="bytes, expected"):
        convert.convert_recording(str(tmp_path / "raw"), 1, 1, str(out))
    assert not out.exists() or os.listdir(out) == []


def test_checksum_mismatch_is_rejected(tmp_path):
    rng = np.random.default_rng(1)
    stem = convert.trial_stem(1, 1, 1, 1)
    write_trial(str(tmp_path), stem, rng, break_checksum=True)
    with pytest.raises(convert.InvalidRecording, match="checksum mismatch on F1"):
        convert.read_trial_mv(str(tmp_path / (stem + ".hea")))


def test_wrong_length_trial_is_rejected(tmp_path):
    rng = np.random.default_rng(2)
    stem = convert.trial_stem(1, 1, 1, 1)
    write_trial(str(tmp_path), stem, rng, n_samples=100)
    with pytest.raises(convert.InvalidRecording, match="100 samples"):
        convert.read_trial_mv(str(tmp_path / (stem + ".hea")))


def test_values_that_would_clip_are_rejected():
    mv = np.array([[0.0, 20.0]])  # 20 mV needs 40000 counts at 5e-4 mV/count
    with pytest.raises(convert.InvalidRecording, match="does not fit int16"):
        convert.quantise(mv, convert.DEFAULT_SCALE_MV, "synthetic")


def test_emg_reader_rejects_truncated_file(recording):
    tmp_path, _, _ = recording
    out = tmp_path / "out"
    convert.convert_recording(str(tmp_path / "raw"), 1, 1, str(out))
    path = out / "s1_p1.emg"
    with open(path, "r+b") as f:
        f.truncate(os.path.getsize(path) - 1)
    with pytest.raises(InvalidEmgFile, match="header implies"):
        read_emg(path)
