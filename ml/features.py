"""Window schedule and hand-crafted features, shared by training and export.

The classifier on QNX must select the same samples and compute the same features.
Everything here works on int16 counts as stored in `.emg` files.

Window schedule (sample rate fs in Hz, hop H = 50 ms):
    b(k) = floor(k * fs * H / 1000),  b(0) = 0
    hop k    = samples [b(k-1), b(k))
    window k = samples [b(k-4), b(k))   for k >= 4
At 2048 Hz this gives hops of 102 or 103 samples and windows of 409 or 410, with no
drift: 20 hops are exactly 2048 samples.

Features per channel, in this order: RMS, mean absolute value, zero crossings,
waveform length, slope sign changes. The window mean is removed first. Zero crossings
and slope sign changes ignore steps smaller than `DEADBAND` counts.
"""

import numpy as np

HOP_MS = 50
HOPS_PER_WINDOW = 4
N_FEATURES_PER_CHANNEL = 5
FEATURE_NAMES = ("rms", "mav", "zc", "wl", "ssc")

# 20 counts = 10 microvolts at 0.5 uV per count, about the resting signal level.
DEADBAND = 20


def boundary(k: int, sample_rate_hz: int) -> int:
    """b(k): first sample after hop k. Integer arithmetic only."""
    return (k * sample_rate_hz * HOP_MS) // 1000


def window_bounds(n_samples: int, sample_rate_hz: int) -> list:
    """All complete windows inside a contiguous run of `n_samples` samples that starts
    on a hop boundary. Returns (start, end) pairs, end exclusive."""
    out, k = [], HOPS_PER_WINDOW
    while boundary(k, sample_rate_hz) <= n_samples:
        out.append((boundary(k - HOPS_PER_WINDOW, sample_rate_hz), boundary(k, sample_rate_hz)))
        k += 1
    return out


def window_features(window: np.ndarray) -> np.ndarray:
    """Features of one window. `window` is int16 counts, shape (n, channels).
    Returns float64, shape (channels * 5,), channel-major."""
    n = window.shape[0]
    x = window.astype(np.float64)
    x = x - x.mean(axis=0)
    rms = np.sqrt((x * x).mean(axis=0))
    mav = np.abs(x).mean(axis=0)
    d = np.diff(x, axis=0)
    wl = np.abs(d).sum(axis=0)
    zc = ((x[:-1] * x[1:] < 0) & (np.abs(d) >= DEADBAND)).sum(axis=0)
    ssc = ((d[:-1] * d[1:] < 0)
           & ((np.abs(d[:-1]) >= DEADBAND) | (np.abs(d[1:]) >= DEADBAND))).sum(axis=0)
    # Counts are divided by the window length so 409- and 410-sample windows compare.
    feats = np.stack([rms, mav, zc / n, wl / n, ssc / n], axis=1)
    return feats.reshape(-1)


def segment_features(samples: np.ndarray, sample_rate_hz: int) -> np.ndarray:
    """Features of every complete window in one contiguous segment.
    Returns shape (n_windows, channels * 5)."""
    bounds = window_bounds(samples.shape[0], sample_rate_hz)
    return np.stack([window_features(samples[a:b]) for a, b in bounds])
