"""Gesture set, summary figures and preprocessing of ml/train.py. numpy only; torch is not imported."""

import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

import train  # noqa: E402


def test_gesture_set_is_the_decided_one():
    names = list(train.GESTURES)
    numbers = list(train.GESTURES.values())
    assert len(names) == 6
    assert names[0] == "rest"
    assert names[-1] == "wrist extension" and numbers[-1] == 11
    assert 1 not in numbers                      # lateral prehension is gone
    assert not any("lateral" in n for n in names)
    assert numbers == train.GESTURE_SETS["lateral -> wrist extension"]
    assert not hasattr(train, "SIX_GESTURES")


def test_comparison_sets_are_kept():
    assert train.GESTURE_SETS["earlier six (lateral)"] == [17, 15, 16, 4, 9, 1]
    assert "planned six" not in train.GESTURE_SETS
    assert len(train.GESTURE_SETS) == 5


def test_summarise_per_participant():
    #                 participant 3          participant 7
    y_true = np.array([0, 0, 1, 1,           0, 1, 2, 2, 2])
    y_pred = np.array([0, 1, 1, 1,           0, 1, 2, 0, 0])
    conf = np.array([0.9, 0.7, 0.5, 0.9,     0.9, 0.9, 0.3, 0.8, 0.2])
    groups = np.array([3, 3, 3, 3,           7, 7, 7, 7, 7])
    s = train.summarise(y_true, y_pred, conf, groups, 3)

    assert s["participant_accuracy_each"] == {3: 0.75, 7: 0.6}
    assert s["participant_accuracy"]["min"] == 0.6
    assert s["participant_accuracy"]["max"] == 0.75
    assert s["n_windows"] == 9
    assert np.isclose(s["accuracy"], 6 / 9)
    assert s["confusion"] == [[2, 1, 0], [0, 3, 0], [2, 0, 1]]
    assert np.allclose(s["recall_per_class"], [2 / 3, 1.0, 1 / 3])
    # confidence >= 0.6: rows 0, 1, 3, 4, 5, 7 -> 4 right, 2 wrong
    assert np.isclose(s["share_above_floor"], 6 / 9)
    assert np.isclose(s["accuracy_above_floor"], 4 / 6)
    assert np.isclose(s["wrong_and_above_floor"], 2 / 9)


def test_summarise_goes_through_json():
    import json

    y = np.array([0, 1])
    s = train.summarise(y, y, np.array([1.0, 1.0]), np.array([1, 2]), 2)
    assert json.loads(json.dumps(s))["participant_accuracy_each"] == {"1": 1.0, "2": 1.0}


# --- preprocessing -------------------------------------------------------------------------

def raw_features(rows, seed):
    """Non-negative rows shaped like features.py output: 8 channels x (rms, mav, zc, wl, ssc)."""
    return np.random.default_rng(seed).uniform(0.0, 400.0, size=(rows, 40))


def test_log_columns_are_rms_mav_wl():
    cols = train.log_columns(40)
    assert cols.tolist() == [0, 1, 3, 5, 6, 8, 10, 11, 13, 15, 16, 18, 20, 21, 23, 25, 26, 28,
                             30, 31, 33, 35, 36, 38]
    assert len(cols) == 24
    assert cols.tolist() == [i for i in range(40) if i % 5 in (0, 1, 3)]


def test_compress_logs_those_columns_only():
    x = raw_features(16, seed=1).astype(np.float32)
    before = x.copy()
    c = train.compress(x)
    assert np.array_equal(x, before) and x.dtype == np.float32      # input is not modified
    assert c.dtype == np.float64 and c.shape == x.shape
    cols = train.log_columns(40)
    rest = np.setdiff1d(np.arange(40), cols)
    assert rest.tolist() == [i for i in range(40) if i % 5 in (2, 4)]   # zc and ssc
    assert np.array_equal(c[:, cols], np.log1p(x[:, cols].astype(np.float64)))
    assert not np.array_equal(c[:, cols], x[:, cols])
    assert c[:, rest].tobytes() == x[:, rest].astype(np.float64).tobytes()   # bit-equal


def test_zero_std_column_is_normalised_to_zero():
    x = raw_features(8, seed=2)
    x[:, 2] = 0.25          # a zero-crossing column that never changes
    x[:, 5] = 0.0           # a flat channel's rms, a log column
    mean, std = train.fit_normaliser(x)
    assert std[2] == 1.0 and std[5] == 1.0
    assert (std > 0).all() and np.count_nonzero(std == 1.0) == 2
    out = train.preprocess(x, mean, std)
    assert out.dtype == np.float32 and out.shape == x.shape
    assert np.isfinite(out).all()
    assert (out[:, 2] == 0.0).all() and (out[:, 5] == 0.0).all()
    moving = np.setdiff1d(np.arange(40), [2, 5])
    assert np.allclose(out[:, moving].mean(axis=0), 0.0, atol=1e-6)
    assert np.allclose(out[:, moving].std(axis=0), 1.0, atol=1e-6)


def test_normaliser_is_fitted_on_the_training_rows_only():
    x_train, x_eval = raw_features(32, seed=3), raw_features(8, seed=4) + 50.0
    mean, std = train.fit_normaliser(x_train)
    c = train.compress(x_train)
    assert np.array_equal(mean, c.mean(axis=0)) and np.array_equal(std, c.std(axis=0))
    mean0, std0 = mean.copy(), std.copy()
    out = train.preprocess(x_eval, mean, std)
    assert np.array_equal(mean, mean0) and np.array_equal(std, std0)   # evaluation rows change nothing
    assert np.array_equal(out, ((train.compress(x_eval) - mean0) / std0).astype(np.float32))
    mean2, std2 = train.fit_normaliser(x_train)                        # and fitting again agrees
    assert np.array_equal(mean2, mean0) and np.array_equal(std2, std0)
