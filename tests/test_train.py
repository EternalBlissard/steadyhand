"""Gesture set and summary figures of ml/train.py. numpy only; torch is not imported."""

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
