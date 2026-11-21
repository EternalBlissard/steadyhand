"""Tests for the window schedule and features.  Run: python -m pytest tests/test_features.py"""

import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

import features  # noqa: E402

FS = 2048


def test_hops_are_102_or_103_samples_in_the_documented_pattern():
    hops = [features.boundary(k, FS) - features.boundary(k - 1, FS) for k in range(1, 41)]
    assert hops[:5] == [102, 102, 103, 102, 103]
    assert set(hops) == {102, 103}
    assert hops[:20] == hops[20:]


def test_schedule_has_no_drift():
    assert features.boundary(20, FS) == 2048
    assert features.boundary(72000, FS) == 2048 * 3600


def test_windows_are_409_or_410_samples_and_stay_inside_the_segment():
    bounds = features.window_bounds(10240, FS)
    assert len(bounds) == 97  # hops 4..100 of a 5 s trial
    assert bounds[0] == (0, 409)
    assert bounds[-1][1] == 10240
    assert {b - a for a, b in bounds} == {409, 410}
    assert all(b2 - b1 in (102, 103) for (_, b1), (_, b2) in zip(bounds, bounds[1:]))


def test_trial_length_keeps_the_global_phase():
    # A 5 s trial is a whole number of 20-hop cycles, so windows cut per trial are the
    # same samples as windows cut on the concatenated file.
    assert 10240 % features.boundary(20, FS) == 0


def test_short_segment_has_no_window():
    assert features.window_bounds(408, FS) == []


def test_features_of_a_known_signal():
    # Square wave +-100 counts, period 4 samples, one channel, 409 samples.
    x = np.tile(np.array([100, 100, -100, -100], dtype=np.int16), 103)[:409].reshape(-1, 1)
    f = features.window_features(x)
    rms, mav, zc, wl, ssc = f
    assert abs(rms - 100) < 0.5 and abs(mav - 100) < 0.5
    assert zc * 409 == 204          # one crossing every 2 samples
    assert wl * 409 == 204 * 200    # each crossing is a 200-count step
    assert ssc == 0                 # slopes alternate with zero, never plus then minus


def test_slope_sign_changes_of_a_triangle_wave():
    # 0, 100, 0, -100 repeating: slopes are +100, -100, -100, +100, so the sign flips
    # at every second sample.
    x = np.tile(np.array([0, 100, 0, -100], dtype=np.int16), 103)[:409].reshape(-1, 1)
    ssc = features.window_features(x)[4]
    assert round(ssc * 409) == 204


def test_small_steps_are_ignored_by_the_deadband():
    x = np.tile(np.array([5, -5], dtype=np.int16), 205)[:409].reshape(-1, 1)
    _, _, zc, _, ssc = features.window_features(x)
    assert zc == 0 and ssc == 0


def test_constant_offset_does_not_change_features():
    rng = np.random.default_rng(0)
    x = rng.integers(-500, 500, size=(410, 8)).astype(np.int16)
    assert np.allclose(features.window_features(x), features.window_features(x + 1000))


def test_feature_layout_is_channel_major():
    x = np.zeros((409, 3), dtype=np.int16)
    x[::2, 1] = 300
    f = features.window_features(x).reshape(3, 5)
    assert f[0].tolist() == [0, 0, 0, 0, 0] and f[2].tolist() == [0, 0, 0, 0, 0]
    assert f[1, 0] > 100
