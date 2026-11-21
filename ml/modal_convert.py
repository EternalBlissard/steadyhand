"""Convert GRABMyo to `.emg` files on Modal (CPU only).

Reads the raw dataset from the Modal Volume `grabmyo` (mounted read-only; layout
`raw/Session{1..3}/...`) and writes `.emg` files, sidecars and a summary to the
Volume `steadyhand` under `emg/`.

Run from the repository root:
    modal run ml/modal_convert.py --limit 2     smoke test, 2 recordings
    modal run ml/modal_convert.py               all 129 recordings

Each converted recording is read back and compared with the source in millivolts.
"""

import json
import os

import modal

ML_DIR = os.path.dirname(os.path.abspath(__file__))
RAW, OUT = "/raw_vol", "/out_vol"
N_SESSIONS, N_PARTICIPANTS = 3, 43

app = modal.App("steadyhand-convert")
raw_volume = modal.Volume.from_name("grabmyo").read_only()
out_volume = modal.Volume.from_name("steadyhand", create_if_missing=True)
image = (
    modal.Image.debian_slim(python_version="3.12")
    .pip_install("numpy==2.1.3")
    .add_local_dir(ML_DIR, remote_path="/root/sh_ml", ignore=["__pycache__", "*.pyc"])
)


@app.function(image=image, volumes={RAW: raw_volume, OUT: out_volume}, cpu=1.0,
              memory=2048, timeout=900, max_containers=10)
def convert_one(session: int, participant: int) -> dict:
    import sys

    sys.path.insert(0, "/root/sh_ml")
    import numpy as np

    import convert
    from emg_format import read_emg

    out_dir = os.path.join(OUT, "emg")
    result = {"session": session, "participant": participant}
    try:
        meta = convert.convert_recording(os.path.join(RAW, "raw"), session, participant, out_dir)
    except convert.InvalidRecording as e:
        result.update(ok=False, error=str(e))
        return result

    # Independent read-back: every segment against the source, in millivolts.
    header, samples = read_emg(os.path.join(out_dir, meta["file"]))
    folder = os.path.join(RAW, "raw", f"Session{session}", f"session{session}_participant{participant}")
    worst = 0.0
    for seg in meta["segments"]:
        want = convert.read_trial_mv(os.path.join(folder, seg["source"] + ".hea"))
        got = samples[seg["start"] : seg["start"] + seg["n_samples"]] * header.scale_mv
        worst = max(worst, float(np.abs(got - want).max()))
    out_volume.commit()
    result.update(
        ok=worst <= header.scale_mv / 2 + 1e-12,
        file=meta["file"],
        n_samples=header.n_samples,
        n_channels=header.n_channels,
        peak_mv=meta["peak_mv"],
        max_abs_count=int(np.abs(samples.astype(np.int32)).max()),
        read_back_max_error_mv=worst,
        flat_channels=[int(c) for c in np.flatnonzero(samples.std(axis=0) == 0)],
    )
    return result


@app.function(image=image, volumes={OUT: out_volume}, timeout=300)
def write_summary(results: list) -> None:
    os.makedirs(os.path.join(OUT, "emg"), exist_ok=True)
    with open(os.path.join(OUT, "emg", "conversion_summary.json"), "w") as f:
        json.dump(results, f, indent=1)
    out_volume.commit()


@app.local_entrypoint()
def main(limit: int = 0):
    jobs = [(s, p) for s in range(1, N_SESSIONS + 1) for p in range(1, N_PARTICIPANTS + 1)]
    if limit:
        jobs = jobs[:limit]
    results = sorted(convert_one.starmap(jobs), key=lambda r: (r["session"], r["participant"]))
    write_summary.remote(results)
    good = [r for r in results if r["ok"]]
    print(f"converted {len(good)} of {len(results)} recordings")
    for r in results:
        if not r["ok"]:
            print("FAILED", r)
    if good:
        print("peak mV over all:", max(r["peak_mv"] for r in good))
        print("largest count:", max(r["max_abs_count"] for r in good), "of 32767")
        print("worst read-back error mV:", max(r["read_back_max_error_mv"] for r in good))
        print("recordings with a flat channel:", sum(bool(r["flat_channels"]) for r in good))
