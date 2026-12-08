"""ml/dataset.py: windows stay inside their segment, labels and trials are per window, the
trial split is disjoint, session 3 is refused. numpy only; Modal and torch are not imported."""
import ast
import json
import os
import sys

import numpy as np
import pytest

ROOT = os.path.join(os.path.dirname(__file__), "..")
sys.path.insert(0, os.path.join(ROOT, "ml"))

import convert  # noqa: E402
import dataset  # noqa: E402
import features  # noqa: E402
import train  # noqa: E402
from emg_format import read_emg  # noqa: E402

RATE = 2048
# Listed out of sample order on purpose; gaps lie between the segments.
SEGMENTS = [
    {"gesture": 15, "trial": 6, "start": 10400, "n_samples": 1000},   # not a multiple of the hop
    {"gesture": 17, "trial": 1, "start": 100, "n_samples": 10240},    # one whole trial
    {"gesture": 4, "trial": 3, "start": 11500, "n_samples": 300},     # shorter than a window
]
N_RECORDING = 12000


def synthetic():
    rng = np.random.default_rng(3)
    return rng.integers(-3000, 3000, size=(N_RECORDING, 8)).astype(np.int16)


def owners(start, end, segments=SEGMENTS):
    """Segments that hold the whole range [start, end)."""
    return [s for s in segments if s["start"] <= start and end <= s["start"] + s["n_samples"]]


def replay():
    stem = os.path.join(ROOT, "data", "sample", "replay_p18")
    header, samples = read_emg(stem + ".emg")
    with open(stem + ".json") as f:
        meta = json.load(f)
    segments = [dict(s, start=s["replay_start"]) for s in meta["segments"]]
    return header, samples, segments, meta


# --- windows ---------------------------------------------------------------------------

def test_no_window_crosses_a_segment():
    windows = dataset.segment_windows(SEGMENTS, RATE, N_RECORDING)
    per_segment = [[w for w in windows if owners(w[0], w[1]) == [s]] for s in SEGMENTS]
    assert sum(len(p) for p in per_segment) == len(windows)     # exactly one segment each
    assert [len(p) for p in per_segment] == [6, 97, 0]          # the short segment gives no rows
    assert windows == per_segment[0] + per_segment[1]           # segment order, then window order
    assert {b - a for a, b, _, _ in windows} == {409, 410}
    for seg, rows in zip(SEGMENTS[:2], per_segment):
        assert rows[0][0] == seg["start"]                       # the schedule restarts at k = 0
        assert [(a - seg["start"], b - seg["start"]) for a, b, _, _ in rows] == \
            features.window_bounds(seg["n_samples"], RATE)


def test_windows_read_their_own_samples_and_nothing_else():
    samples = synthetic()
    windows = dataset.segment_windows(SEGMENTS, RATE, N_RECORDING)
    x, _, _ = dataset.recording_features(samples, SEGMENTS, RATE)
    assert len(x) == len(windows)
    for row, (a, b, _, _) in zip(x, windows):
        assert np.array_equal(row, features.window_features(samples[a:b]).astype(np.float32))
    assert len(np.unique(x, axis=0)) == len(x)                  # a shifted range would show

    # Everything no window covers may change without changing a single feature.
    covered = np.zeros(N_RECORDING, dtype=bool)
    for a, b, _, _ in windows:
        covered[a:b] = True
    assert not covered[:100].any() and not covered[10340:10400].any()
    assert not covered[11400:].any()                            # gap, short segment, tail
    other = samples.copy()
    other[~covered] = 12345
    x2, _, _ = dataset.recording_features(other, SEGMENTS, RATE)
    assert np.array_equal(x, x2)


def test_recording_features_equal_segment_features_on_the_replay_file():
    """The loop that `extract()` had: one `segment_features` call per segment slice."""
    header, samples, segments, _ = replay()
    old_x, old_g, old_t = [], [], []
    for seg in segments:
        rows = features.segment_features(
            samples[seg["start"]: seg["start"] + seg["n_samples"]], header.sample_rate_hz)
        old_x.append(rows)
        old_g += [seg["gesture"]] * len(rows)
        old_t += [seg["trial"]] * len(rows)
    x, gesture, trial = dataset.recording_features(samples, segments, header.sample_rate_hz)
    assert np.array_equal(x, np.concatenate(old_x).astype(np.float32))
    assert np.array_equal(gesture, np.array(old_g, dtype=np.int16))
    assert np.array_equal(trial, np.array(old_t, dtype=np.int16))


def test_replay_joins_are_excluded():
    header, samples, segments, meta = replay()
    assert meta["joins"] == [10240, 20480, 30720] and samples.shape[0] == 40960
    windows = dataset.segment_windows(segments, header.sample_rate_hz, samples.shape[0])
    assert len(windows) == 388
    for seg in segments:
        assert sum(1 for w in windows if owners(w[0], w[1], segments) == [seg]) == 97
    for a, b, _, _ in windows:
        for join in meta["joins"]:
            assert not (a < join < b)                           # samples join-1 and join together
    x, _, _ = dataset.recording_features(samples, segments, header.sample_rate_hz)
    assert x.shape == (388, 40)


def test_labels_and_trials_are_per_window():
    samples = synthetic()
    windows = dataset.segment_windows(SEGMENTS, RATE, N_RECORDING)
    x, gesture, trial = dataset.recording_features(samples, SEGMENTS, RATE)
    assert len(x) == len(gesture) == len(trial) == len(windows) == 103
    assert (x.dtype, gesture.dtype, trial.dtype) == (np.float32, np.int16, np.int16)
    assert x.shape[1] == 8 * features.N_FEATURES_PER_CHANNEL
    for (a, b, g, t), row_g, row_t in zip(windows, gesture, trial):
        (seg,) = owners(a, b)
        assert (g, t) == (seg["gesture"], seg["trial"]) == (row_g, row_t)


def test_a_recording_without_a_full_window_gives_empty_arrays():
    x, gesture, trial = dataset.recording_features(synthetic(), SEGMENTS[2:], RATE)
    assert x.shape == (0, 40) and gesture.shape == (0,) and trial.shape == (0,)
    assert (x.dtype, gesture.dtype, trial.dtype) == (np.float32, np.int16, np.int16)


def test_bad_sidecar_is_refused():
    a = {"gesture": 17, "trial": 1, "start": 0, "n_samples": 1024}
    overlapping = {"gesture": 15, "trial": 1, "start": 1023, "n_samples": 1024}
    touching = {"gesture": 15, "trial": 1, "start": 1024, "n_samples": 1024}
    assert len(dataset.segment_windows([a, touching], RATE, 2048)) == 14   # 7 each
    with pytest.raises(ValueError, match="overlap"):
        dataset.segment_windows([a, overlapping], RATE, 4096)
    with pytest.raises(ValueError, match="overlap"):
        dataset.segment_windows([overlapping, a], RATE, 4096)
    with pytest.raises(ValueError, match="not inside"):
        dataset.segment_windows([a, touching], RATE, 2047)       # past the end by one sample
    with pytest.raises(ValueError, match="not inside"):
        dataset.segment_windows([dict(a, start=-1)], RATE, 4096)
    with pytest.raises(ValueError, match="not inside"):
        dataset.recording_features(synthetic(), [dict(a, start=N_RECORDING - 1000)], RATE)


# --- trial split and subset --------------------------------------------------------------

def table():
    """One recording: every gesture in every trial, three windows each, all rows different."""
    g, t = np.meshgrid(np.arange(1, convert.N_GESTURES + 1), np.arange(1, convert.N_TRIALS + 1))
    gesture = np.repeat(g.ravel(), 3).astype(np.int16)
    trial = np.repeat(t.ravel(), 3).astype(np.int16)
    x = np.arange(len(gesture) * 4, dtype=np.float32).reshape(-1, 4)
    return {(1, 18): (x, gesture, trial)}, x, gesture, trial


def test_trial_splits_are_disjoint():
    assert not set(dataset.TRAIN_TRIALS) & set(dataset.EVAL_TRIALS)
    assert set(dataset.TRAIN_TRIALS) | set(dataset.EVAL_TRIALS) == \
        set(range(1, convert.N_TRIALS + 1))
    trials = np.arange(1, convert.N_TRIALS + 1, dtype=np.int16)
    is_train = dataset.in_trials(dataset.TRAIN_TRIALS)(trials)
    is_eval = dataset.in_trials(dataset.EVAL_TRIALS)(trials)
    assert is_train.dtype == bool and is_eval.dtype == bool
    assert not (is_train & is_eval).any() and (is_train | is_eval).all()
    assert np.array_equal(is_train, trials <= 5) and np.array_equal(is_eval, trials >= 6)

    data, x, gesture, trial = table()
    gestures = list(train.GESTURES.values())
    xt, _ = dataset.subset(data, (1, 18), gestures, dataset.in_trials(dataset.TRAIN_TRIALS))
    xe, _ = dataset.subset(data, (1, 18), gestures, dataset.in_trials(dataset.EVAL_TRIALS))
    rows = lambda m: {tuple(r) for r in m}  # noqa: E731
    assert len(xt) == 6 * 5 * 3 and len(xe) == 6 * 2 * 3
    assert not rows(xt) & rows(xe)
    wanted = np.isin(gesture, gestures)
    assert rows(xt) == rows(x[wanted & (trial <= 5)])
    assert rows(xe) == rows(x[wanted & (trial >= 6)])
    assert rows(xt) | rows(xe) == rows(dataset.subset(data, (1, 18), gestures)[0])


def test_subset_keeps_listed_gestures_in_class_order():
    data, x, gesture, _ = table()
    gestures = list(train.GESTURES.values())
    assert gestures == [17, 15, 16, 4, 9, 11]
    xs, y = dataset.subset(data, (1, 18), gestures)
    keep = np.isin(gesture, gestures)
    assert np.array_equal(xs, x[keep])                          # rows and their order are kept
    assert len(y) == len(xs) == 6 * convert.N_TRIALS * 3
    assert set(gesture[keep]) == set(gestures)
    assert [gestures[c] for c in y] == list(gesture[keep])      # class = position in `gestures`
    assert y[gesture[keep] == 17].tolist() == [0] * 21
    assert y[gesture[keep] == 11].tolist() == [5] * 21
    assert np.array_equal(x, data[(1, 18)][0]) and len(x) == len(gesture)   # input untouched


# --- sessions ----------------------------------------------------------------------------

def test_session_3_is_refused():
    assert dataset.SESSIONS == (1, 2)
    dataset.require_session(1)
    dataset.require_session(2)
    for bad in (3, 0, 4, -1, "3", None):
        with pytest.raises(ValueError, match="refused"):
            dataset.require_session(bad)


# --- ml/modal_train.py, read as text (importing it needs Modal) ----------------------------

def modal_tree():
    with open(os.path.join(ROOT, "ml", "modal_train.py")) as f:
        return ast.parse(f.read())


def test_modal_file_uses_the_module():
    tree = modal_tree()
    nodes = list(ast.walk(tree))
    names = {n.id for n in nodes if isinstance(n, ast.Name)}
    attrs = {(n.value.id, n.attr) for n in nodes
             if isinstance(n, ast.Attribute) and isinstance(n.value, ast.Name)}

    # Windows come from dataset.recording_features, not from a loop of its own.
    assert "segment_features" not in {a for _, a in attrs} | names
    assert "features" not in names
    assert ("dataset", "recording_features") in attrs

    # The trial split is the module's; no `t <= 5` / `t >= 6` is left.
    for n in nodes:
        if isinstance(n, ast.Compare):
            assert not (isinstance(n.left, ast.Name) and n.left.id == "t"), ast.unparse(n)
    assert ("dataset", "TRAIN_TRIALS") in attrs and ("dataset", "EVAL_TRIALS") in attrs

    # No function of its own shadows the module's.
    defined = {n.name for n in nodes if isinstance(n, ast.FunctionDef)}
    assert not defined & {"subset", "require_session", "in_trials", "segment_windows"}
    assert ("dataset", "subset") in attrs and ("dataset", "require_session") in attrs

    # SESSIONS is dataset.SESSIONS, assigned once.
    assigned = [n for n in nodes if isinstance(n, ast.Assign)
                and any(isinstance(t, ast.Name) and t.id == "SESSIONS" for t in n.targets)]
    assert [ast.unparse(n.value) for n in assigned] == ["dataset.SESSIONS"]


def test_modal_file_has_no_literal_session_3():
    """The only 3 allowed is the digit count of round(value, 3) in the printed tables."""
    tree = modal_tree()
    rounding = {id(n.args[1]) for n in ast.walk(tree)
                if isinstance(n, ast.Call) and isinstance(n.func, ast.Name)
                and n.func.id == "round" and len(n.args) == 2}
    threes = [n for n in ast.walk(tree) if isinstance(n, ast.Constant)
              and type(n.value) is int and n.value == 3 and id(n) not in rounding]
    assert not threes, [n.lineno for n in threes]
