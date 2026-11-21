"""Measure the GRABMyo noise floor from the source files, in microvolts.

Run from the repository root:  modal run ml/noise_floor.py
Results of the 2026-11-21 run are in docs/noise-floor.md.

Reads only rest trials (gesture 17) from the read-only `grabmyo` volume.
For F1..F8 (the channels we use) and U1..U4 (unconnected amplifier inputs):
  - RMS of each whole 5 s rest trial, mean removed
  - quietest 200 ms window RMS in each rest trial
Writes nothing to any volume.
"""

import os

import modal

ML_DIR = os.path.dirname(os.path.abspath(__file__))
app = modal.App("steadyhand-noise-floor")
raw_volume = modal.Volume.from_name("grabmyo").read_only()
image = (
    modal.Image.debian_slim(python_version="3.12")
    .pip_install("numpy==2.1.3")
    .add_local_dir(ML_DIR, remote_path="/root/sh_ml", ignore=["__pycache__", "*.pyc"])
)
CH = [f"F{i}" for i in range(1, 9)] + ["U1", "U2", "U3", "U4"]


@app.function(image=image, volumes={"/raw_vol": raw_volume}, cpu=1.0, memory=1024,
              timeout=600, max_containers=10)
def rest_stats(session: int, participant: int):
    import sys

    sys.path.insert(0, "/root/sh_ml")
    import numpy as np

    import convert

    folder = f"/raw_vol/raw/Session{session}/session{session}_participant{participant}"
    rows = []
    for trial in range(1, 8):
        stem = convert.trial_stem(session, participant, 17, trial)
        mv = convert.read_trial_mv(os.path.join(folder, stem + ".hea"), CH)
        uv = (mv - mv.mean(axis=0)) * 1000.0
        whole = np.sqrt((uv ** 2).mean(axis=0))
        w = 410
        n = uv.shape[0] // w
        win = uv[: n * w].reshape(n, w, -1)
        win = win - win.mean(axis=1, keepdims=True)
        quiet = np.sqrt((win ** 2).mean(axis=1)).min(axis=0)
        # quantisation error actually introduced by the converter on this trial
        q = np.rint(mv / convert.DEFAULT_SCALE_MV) * convert.DEFAULT_SCALE_MV
        qerr = np.sqrt((((q - mv) * 1000.0) ** 2).mean(axis=0))
        rows.append((whole.tolist(), quiet.tolist(), qerr.tolist()))
    return rows


@app.local_entrypoint()
def main():
    import numpy as np

    jobs = [(s, p) for s in (1, 2, 3) for p in range(1, 44)]
    whole, quiet, qerr = [], [], []
    for rows in rest_stats.starmap(jobs):
        for a, b, c in rows:
            whole.append(a); quiet.append(b); qerr.append(c)
    whole, quiet, qerr = np.array(whole), np.array(quiet), np.array(qerr)
    print("rest trials:", whole.shape[0], "scale uV/count:", 0.5)

    def line(name, x):
        p = np.percentile(x, [1, 5, 25, 50, 75, 95])
        print(f"{name:34s} p1 {p[0]:6.2f}  p5 {p[1]:6.2f}  p25 {p[2]:6.2f}  median {p[3]:6.2f}  "
              f"p75 {p[4]:6.2f}  p95 {p[5]:6.2f}  min {x.min():6.2f}")

    print("all values in microvolts RMS")
    line("F1-F8 whole rest trial", whole[:, :8].ravel())
    line("F1-F8 quietest 200 ms window", quiet[:, :8].ravel())
    line("U1-U4 whole rest trial", whole[:, 8:].ravel())
    line("U1-U4 quietest 200 ms window", quiet[:, 8:].ravel())
    line("converter error, F1-F8", qerr[:, :8].ravel())
    print("per-channel median, quietest window:",
          dict(zip(CH, np.round(np.median(quiet, axis=0), 2).tolist())))
