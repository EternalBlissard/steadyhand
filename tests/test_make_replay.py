"""make_replay.py on a small synthetic recording: what is spliced, what is recorded, what is refused."""
import json
import os
import sys

import numpy as np
import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

import make_replay  # noqa: E402
from emg_format import read_emg, write_emg  # noqa: E402

RATE = 2048
TRIAL = 1024   # two alignment blocks; real trials are 10240


def recording(tmp_path, session=2, trial_samples=TRIAL, gestures=(15, 16, 17), trials=(1, 2)):
    """A converted recording as ml/convert.py writes it: trials back to back plus a sidecar."""
    rng = np.random.default_rng(7)
    parts, segments, start = [], [], 0
    for trial in trials:
        for gesture in gestures:
            parts.append(rng.integers(-3000, 3000, size=(trial_samples, 8)).astype(np.int16))
            segments.append({"gesture": gesture, "trial": trial, "start": start, "n_samples": trial_samples,
                             "source": f"session{session}_participant18_gesture{gesture}_trial{trial}"})
            start += trial_samples
    samples = np.concatenate(parts)
    stem = str(tmp_path / f"s{session}_p18")
    write_emg(stem + ".emg", samples, RATE, 5e-4)
    meta = {"file": f"s{session}_p18.emg", "dataset": "GRABMyo v1.1.0", "session": session, "participant": 18,
            "channels": [f"F{i}" for i in range(1, 9)], "sample_rate_hz": RATE, "scale_mv": 5e-4,
            "n_samples": int(samples.shape[0]),
            "gesture_names": {"15": "hand open", "16": "hand close", "17": "rest"}, "segments": segments}
    with open(stem + ".json", "w") as f:
        json.dump(meta, f)
    return stem, samples, {(s["gesture"], s["trial"]): s for s in segments}


def test_default_sequence_and_alignment():
    assert make_replay.parse_sequence(make_replay.DEFAULT_SEQUENCE) == [(17, 1), (15, 1), (16, 1), (17, 2)]
    assert make_replay.align_samples(2048) == 512
    assert make_replay.align_samples(1000) == 50


def test_splice_matches_the_source(tmp_path):
    stem, samples, by_key = recording(tmp_path)
    out = str(tmp_path / "out" / "replay")
    sequence = make_replay.parse_sequence(make_replay.DEFAULT_SEQUENCE)
    sidecar = make_replay.make_replay(stem, out, sequence, selection="picked for a reason")

    header, got = read_emg(out + ".emg")
    assert (header.sample_rate_hz, header.n_channels, header.scale_mv) == (RATE, 8, 5e-4)
    assert header.n_samples == 4 * TRIAL == sidecar["n_samples"]
    for i, key in enumerate(sequence):
        src = by_key[key]
        assert np.array_equal(got[i * TRIAL:(i + 1) * TRIAL], samples[src["start"]:src["start"] + TRIAL])
        seg = sidecar["segments"][i]
        assert (seg["gesture"], seg["trial"]) == key
        assert seg["source"] == src["source"] and seg["source_file"] == "s2_p18.emg"
        assert seg["source_start"] == src["start"] and seg["replay_start"] == i * TRIAL
        assert seg["n_samples"] == TRIAL and seg["duration_s"] == TRIAL / RATE
    assert [s["label"] for s in sidecar["segments"]] == ["rest", "hand open", "hand close", "rest"]

    assert sidecar["joins"] == [TRIAL, 2 * TRIAL, 3 * TRIAL]
    assert open(out + ".joins").read() == f"{TRIAL}\n{2 * TRIAL}\n{3 * TRIAL}\n"
    on_disk = json.load(open(out + ".json"))
    assert on_disk == sidecar
    assert on_disk["session"] == 2 and on_disk["participant"] == 18
    assert on_disk["selection"] == "picked for a reason"
    assert "not naturally continuous" in on_disk["note"] and "discontinuity" in on_disk["note"]
    assert not os.path.exists(out + ".emg.tmp")


def refused(tmp_path, stem, sequence, match):
    out = str(tmp_path / "refused")
    with pytest.raises(make_replay.InvalidReplay, match=match):
        make_replay.make_replay(stem, out, sequence)
    assert not any(os.path.exists(out + ext) for ext in (".emg", ".joins", ".json", ".emg.tmp"))


def test_trial_used_twice_is_refused(tmp_path):
    stem, _, _ = recording(tmp_path)
    refused(tmp_path, stem, [(17, 1), (15, 1), (17, 1)], "used twice")


def test_missing_trial_is_refused(tmp_path):
    stem, _, _ = recording(tmp_path)
    refused(tmp_path, stem, [(17, 1), (3, 1)], "no gesture 3 trial 1")


def test_session_3_is_refused(tmp_path):
    stem, _, _ = recording(tmp_path, session=3)
    refused(tmp_path, stem, [(17, 1)], "session 3")


def test_segment_that_would_put_a_join_inside_a_hop_is_refused(tmp_path):
    stem, _, _ = recording(tmp_path, trial_samples=1000)
    refused(tmp_path, stem, [(17, 1), (15, 1)], "multiple of 512")


def test_sidecar_that_does_not_describe_the_file_is_refused(tmp_path):
    stem, _, _ = recording(tmp_path)
    meta = json.load(open(stem + ".json"))
    meta["n_samples"] += 1
    json.dump(meta, open(stem + ".json", "w"))
    refused(tmp_path, stem, [(17, 1)], "does not describe")


@pytest.mark.parametrize("text", ["", "17", "17:a", "17:1,,15:1", "17-1"])
def test_bad_sequence_text(text):
    with pytest.raises(make_replay.InvalidReplay):
        make_replay.parse_sequence(text)
