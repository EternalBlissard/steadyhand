"""Which samples become which training rows. numpy and `features` only: no torch, no Modal,
no file access, so the host tests can import it.

Rules kept here:
    sessions      1 and 2 only. Session 3 is the untouched final test set and is refused.
    windows       a recording is split into its segments first; the window schedule of
                  `features.window_bounds` restarts at every segment start, so no window
                  holds samples of two segments.
    labels        one gesture and one trial per window row, those of its segment.
    trial split   within a session, trials 1-5 train and trials 6-7 evaluate.
"""

import numpy as np

import features

SESSIONS = (1, 2)          # never 3
TRAIN_TRIALS = (1, 2, 3, 4, 5)
EVAL_TRIALS = (6, 7)


def require_session(session) -> None:
    """Raises ValueError for any session that is not 1 or 2."""
    if session not in SESSIONS:
        raise ValueError(f"session {session!r} is refused: only sessions {SESSIONS} are read; "
                         "session 3 is the untouched test set")


# The one exception, docs/ml-final-evaluation.md: session 3 as the evaluation session of
# ml/modal_final_eval.py::final, with the confirmation word. Never a training session.
FINAL_SESSION = 3
FINAL_CONFIRM = "session-3-once"


def require_evaluation_session(session, confirm=None) -> None:
    """The session a final-evaluation job evaluates on: 1 or 2 as `require_session` (the dry
    run), or FINAL_SESSION when `confirm` is FINAL_CONFIRM. Raises ValueError otherwise."""
    if type(session) is int and session == FINAL_SESSION and confirm == FINAL_CONFIRM:
        return
    require_session(session)


def segment_windows(segments, sample_rate_hz: int, n_recording: int) -> list:
    """Every complete window of every segment as (start, end, gesture, trial), end exclusive,
    in sample indices of the recording; segment order, then window order.

    `segments` are sidecar entries with `start`, `n_samples`, `gesture`, `trial`.
    `n_recording` is the length of the recording in samples. A segment shorter than one
    window gives no rows. Raises ValueError when a segment is not inside the recording or
    two segments overlap."""
    spans = []
    for i, seg in enumerate(segments):
        start, n = int(seg["start"]), int(seg["n_samples"])
        if start < 0 or n < 0 or start + n > n_recording:
            raise ValueError(f"segment {i} [{start}, {start + n}) is not inside the recording "
                             f"of {n_recording} samples")
        spans.append((start, start + n, i))
    spans.sort()
    for (a0, a1, i), (b0, _, j) in zip(spans, spans[1:]):
        if b0 < a1:
            raise ValueError(f"segments {i} and {j} overlap at sample {b0}")
    out = []
    for seg in segments:
        start = int(seg["start"])
        for a, b in features.window_bounds(int(seg["n_samples"]), sample_rate_hz):
            out.append((start + a, start + b, int(seg["gesture"]), int(seg["trial"])))
    return out


def recording_features(samples: np.ndarray, segments, sample_rate_hz: int):
    """Feature rows of one recording: (x float32, gesture int16, trial int16), one entry per
    window of `segment_windows`. `samples` is int16 counts, shape (n, channels)."""
    windows = segment_windows(segments, sample_rate_hz, samples.shape[0])
    if windows:
        x = np.stack([features.window_features(samples[a:b]) for a, b, _, _ in windows])
    else:
        x = np.zeros((0, samples.shape[1] * features.N_FEATURES_PER_CHANNEL))
    return (x.astype(np.float32),
            np.array([w[2] for w in windows], dtype=np.int16),
            np.array([w[3] for w in windows], dtype=np.int16))


def in_trials(trials):
    """A function: trial array -> boolean mask of the rows whose trial is in `trials`."""
    trials = tuple(trials)
    return lambda t: np.isin(t, trials)


def subset(data, key, gestures, trial_ok=None):
    """Windows of one recording for `gestures` (GRABMyo numbers, class order) -> (x, y)."""
    x, g, t = data[key]
    m = np.isin(g, gestures)
    if trial_ok is not None:
        m &= trial_ok(t)
    lut = {gg: i for i, gg in enumerate(gestures)}
    return x[m], np.array([lut[v] for v in g[m]])
