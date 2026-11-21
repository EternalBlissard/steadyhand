"""Convert GRABMyo WFDB trials to `.emg` replay files.

GRABMyo v1.1.0 stores each 5 s trial as a WFDB format-16 record with 32 signals.
Every signal in every file has its own gain and baseline, so the stored 16-bit
counts are not comparable between channels or files. This converter therefore
goes through millivolts and re-quantises with one fixed scale:

    mV    = (count - baseline) / gain
    count = round(mV / scale_mv)        stored as int16

The result matches the source to within half a count of `scale_mv`. Anything that
would clip, any checksum mismatch and any truncated file is rejected; no partial
output is written.

One output file holds one recording (one participant on one day): all trials back
to back, with a JSON sidecar listing each segment. Segment boundaries are
discontinuities in the signal. Windows must not cross them.

Usage:
    python ml/convert.py --raw data/raw/grabmyo --session 1 --participant 1 \
        --out data/processed/emg
"""

import argparse
import json
import os
from dataclasses import dataclass

import numpy as np

from emg_format import write_emg

N_GESTURES = 17
N_TRIALS = 7
N_SIGNALS = 32
SAMPLE_RATE_HZ = 2048
TRIAL_SAMPLES = 10240

# Signal names in file order. U1..U4 are unused inputs.
SIGNAL_NAMES = (
    [f"F{i}" for i in range(1, 17)] + ["U1"] + [f"W{i}" for i in range(1, 7)]
    + ["U2", "U3"] + [f"W{i}" for i in range(7, 13)] + ["U4"]
)

# One forearm ring of eight electrodes.
DEFAULT_CHANNELS = tuple(f"F{i}" for i in range(1, 9))

# 0.5 microvolt per count; int16 then spans about +/- 16.4 mV. GRABMyo peaks near 6 mV.
DEFAULT_SCALE_MV = 5e-4

GESTURE_NAMES = (
    "lateral prehension", "thumb adduction", "thumb and little finger opposition",
    "thumb and index finger opposition", "thumb and index finger extension",
    "thumb and little finger extension", "index and middle finger extension",
    "little finger extension", "index finger extension", "thumb extension",
    "wrist extension", "wrist flexion", "forearm supination", "forearm pronation",
    "hand open", "hand close", "rest",
)


class InvalidRecording(ValueError):
    """A source record is malformed, truncated, inconsistent or out of range."""


@dataclass(frozen=True)
class Signal:
    name: str
    gain: float
    baseline: int
    checksum: int


@dataclass(frozen=True)
class WfdbHeader:
    record: str
    n_signals: int
    sample_rate_hz: float
    n_samples: int
    signals: tuple


def read_wfdb_header(path) -> WfdbHeader:
    """Parse a single-segment, format-16 WFDB header."""
    with open(path) as f:
        lines = [ln.strip() for ln in f if ln.strip() and not ln.startswith("#")]
    try:
        rec = lines[0].split()
        n_signals, rate, n_samples = int(rec[1]), float(rec[2]), int(rec[3])
        signals = []
        for ln in lines[1 : 1 + n_signals]:
            p = ln.split()
            if p[1] != "16":
                raise InvalidRecording(f"{path}: signal format {p[1]}, expected 16")
            gain_part, _, units = p[2].partition("/")
            if units != "mV":
                raise InvalidRecording(f"{path}: units {units!r}, expected mV")
            if "(" in gain_part:
                gain_text, _, rest = gain_part.partition("(")
                baseline = int(rest.rstrip(")"))
            else:
                gain_text, baseline = gain_part, int(p[4])
            gain = float(gain_text)
            if not gain > 0:
                raise InvalidRecording(f"{path}: non-positive gain for {p[-1]}")
            signals.append(Signal(p[-1], gain, baseline, int(p[6])))
    except (IndexError, ValueError) as e:
        if isinstance(e, InvalidRecording):
            raise
        raise InvalidRecording(f"{path}: cannot parse header: {e}") from e
    if len(signals) != n_signals:
        raise InvalidRecording(f"{path}: {len(signals)} signal lines, header says {n_signals}")
    return WfdbHeader(rec[0], n_signals, rate, n_samples, tuple(signals))


def read_trial_mv(hea_path, channels=DEFAULT_CHANNELS) -> np.ndarray:
    """Read one trial and return the selected channels in millivolts, float64,
    shape (n_samples, len(channels)). Checks structure and per-signal checksums."""
    head = read_wfdb_header(hea_path)
    names = [s.name for s in head.signals]
    if names != SIGNAL_NAMES:
        raise InvalidRecording(f"{hea_path}: unexpected signal names or order")
    if head.sample_rate_hz != SAMPLE_RATE_HZ:
        raise InvalidRecording(f"{hea_path}: sample rate {head.sample_rate_hz}")
    if head.n_samples != TRIAL_SAMPLES:
        raise InvalidRecording(f"{hea_path}: {head.n_samples} samples, expected {TRIAL_SAMPLES}")
    dat_path = os.path.splitext(hea_path)[0] + ".dat"
    expected_bytes = head.n_samples * head.n_signals * 2
    actual_bytes = os.path.getsize(dat_path)
    if actual_bytes != expected_bytes:
        raise InvalidRecording(f"{dat_path}: {actual_bytes} bytes, expected {expected_bytes}")
    counts = np.fromfile(dat_path, dtype="<i2").reshape(head.n_samples, head.n_signals)
    sums = counts.astype(np.int64).sum(axis=0) % 65536
    for i, sig in enumerate(head.signals):
        if int(sums[i]) != sig.checksum % 65536:
            raise InvalidRecording(f"{dat_path}: checksum mismatch on {sig.name}")
    idx = [names.index(c) for c in channels]
    gain = np.array([head.signals[i].gain for i in idx])
    baseline = np.array([head.signals[i].baseline for i in idx])
    return (counts[:, idx].astype(np.float64) - baseline) / gain


def quantise(mv: np.ndarray, scale_mv: float, where: str) -> np.ndarray:
    """Millivolts to int16 counts. Rejects non-finite values and clipping."""
    if not np.isfinite(mv).all():
        raise InvalidRecording(f"{where}: non-finite sample")
    q = np.rint(mv / scale_mv)
    if q.min() < -32768 or q.max() > 32767:
        peak = float(np.abs(mv).max())
        raise InvalidRecording(f"{where}: peak {peak:.4f} mV does not fit int16 at {scale_mv} mV/count")
    return q.astype(np.int16)


def trial_stem(session: int, participant: int, gesture: int, trial: int) -> str:
    return f"session{session}_participant{participant}_gesture{gesture}_trial{trial}"


def convert_recording(raw_root, session, participant, out_dir,
                      channels=DEFAULT_CHANNELS, scale_mv=DEFAULT_SCALE_MV) -> dict:
    """Convert all 119 trials of one recording into one `.emg` file plus a sidecar.

    Segment order is trial 1 gestures 1..17, then trial 2, and so on. Returns the
    sidecar contents with conversion statistics. Raises InvalidRecording and writes
    nothing if any trial is unusable.
    """
    folder = os.path.join(raw_root, f"Session{session}", f"session{session}_participant{participant}")
    parts, segments = [], []
    peak_mv, max_err, start = 0.0, 0.0, 0
    for trial in range(1, N_TRIALS + 1):
        for gesture in range(1, N_GESTURES + 1):
            stem = trial_stem(session, participant, gesture, trial)
            mv = read_trial_mv(os.path.join(folder, stem + ".hea"), channels)
            q = quantise(mv, scale_mv, stem)
            peak_mv = max(peak_mv, float(np.abs(mv).max()))
            max_err = max(max_err, float(np.abs(q * scale_mv - mv).max()))
            parts.append(q)
            segments.append({"gesture": gesture, "trial": trial, "start": start,
                             "n_samples": int(q.shape[0]), "source": stem})
            start += q.shape[0]
    samples = np.concatenate(parts)
    name = f"s{session}_p{participant}"
    os.makedirs(out_dir, exist_ok=True)
    meta = {
        "file": name + ".emg",
        "dataset": "GRABMyo v1.1.0",
        "session": session,
        "participant": participant,
        "channels": list(channels),
        "sample_rate_hz": SAMPLE_RATE_HZ,
        "scale_mv": scale_mv,
        "n_samples": int(samples.shape[0]),
        "gesture_names": {str(i + 1): n for i, n in enumerate(GESTURE_NAMES)},
        "segments": segments,
        "note": "Every segment boundary is a discontinuity. Windows must not cross one.",
        "peak_mv": peak_mv,
        "max_requantisation_error_mv": max_err,
    }
    # Write the data file last, so a sidecar never points at a missing or partial file.
    tmp = os.path.join(out_dir, name + ".emg.tmp")
    write_emg(tmp, samples, SAMPLE_RATE_HZ, scale_mv)
    with open(os.path.join(out_dir, name + ".json"), "w") as f:
        json.dump(meta, f, indent=1)
    os.replace(tmp, os.path.join(out_dir, name + ".emg"))
    return meta


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--raw", required=True, help="GRABMyo root containing Session1..3")
    ap.add_argument("--session", type=int, required=True)
    ap.add_argument("--participant", type=int, required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--scale-mv", type=float, default=DEFAULT_SCALE_MV)
    args = ap.parse_args()
    meta = convert_recording(args.raw, args.session, args.participant, args.out,
                             scale_mv=args.scale_mv)
    print(f"{meta['file']}: {meta['n_samples']} samples, peak {meta['peak_mv']:.4f} mV, "
          f"max error {meta['max_requantisation_error_mv']:.2e} mV")


if __name__ == "__main__":
    main()
