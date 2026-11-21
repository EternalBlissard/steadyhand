"""Feature extraction and first accuracy numbers on Modal (CPU only).

Reads `.emg` files from the Volume `steadyhand` (`emg/`), writes features to
`features/` and a report to `reports/first_numbers.json`.

SESSION 3 IS NOT READ. It is the untouched final test set. Everything here uses
sessions 1 and 2 only:
    cross-day      train on session 1, evaluate on session 2 (and the reverse)
    within-session train on session 1 trials 1-5, evaluate on session 1 trials 6-7

Run from the repository root:
    modal run ml/modal_train.py
"""

import json
import os

import modal

ML_DIR = os.path.dirname(os.path.abspath(__file__))
VOL = "/vol"
SESSIONS = (1, 2)          # never 3
N_PARTICIPANTS = 43

app = modal.App("steadyhand-train")
volume = modal.Volume.from_name("steadyhand")
image = (
    modal.Image.debian_slim(python_version="3.12")
    .pip_install("numpy==2.1.3", "torch==2.5.1", index_url="https://download.pytorch.org/whl/cpu",
                 extra_index_url="https://pypi.org/simple")
    .add_local_dir(ML_DIR, remote_path="/root/sh_ml", ignore=["__pycache__", "*.pyc"])
)


@app.function(image=image, volumes={VOL: volume}, cpu=1.0, memory=2048, timeout=900,
              max_containers=10)
def extract(session: int, participant: int) -> int:
    import sys

    sys.path.insert(0, "/root/sh_ml")
    import numpy as np

    import features
    from emg_format import read_emg

    assert session in SESSIONS, "session 3 is the untouched test set"
    name = f"s{session}_p{participant}"
    header, samples = read_emg(f"{VOL}/emg/{name}.emg")
    with open(f"{VOL}/emg/{name}.json") as f:
        meta = json.load(f)
    xs, gesture, trial = [], [], []
    for seg in meta["segments"]:
        x = features.segment_features(
            samples[seg["start"] : seg["start"] + seg["n_samples"]], header.sample_rate_hz)
        xs.append(x)
        gesture += [seg["gesture"]] * len(x)
        trial += [seg["trial"]] * len(x)
    x = np.concatenate(xs).astype(np.float32)
    os.makedirs(f"{VOL}/features", exist_ok=True)
    np.savez(f"{VOL}/features/{name}.npz", x=x, gesture=np.array(gesture, dtype=np.int16),
             trial=np.array(trial, dtype=np.int16))
    volume.commit()
    return int(x.shape[0])


@app.function(image=image, volumes={VOL: volume}, cpu=8.0, memory=8192, timeout=3600)
def train_and_report() -> dict:
    import sys

    sys.path.insert(0, "/root/sh_ml")
    import numpy as np
    import torch

    import train

    torch.set_num_threads(8)
    volume.reload()

    def load(session):
        x, g, t, p = [], [], [], []
        for part in range(1, N_PARTICIPANTS + 1):
            d = np.load(f"{VOL}/features/s{session}_p{part}.npz")
            x.append(d["x"]); g.append(d["gesture"]); t.append(d["trial"])
            p.append(np.full(len(d["x"]), part, dtype=np.int16))
        return tuple(np.concatenate(a) for a in (x, g, t, p))

    data = {s: load(s) for s in SESSIONS}

    def run(train_mask_fn, eval_mask_fn, train_session, eval_session, gestures):
        """gestures: list of GRABMyo gesture numbers in class order."""
        lut = {g: i for i, g in enumerate(gestures)}
        xt, gt, tt, _ = data[train_session]
        xe, ge, te, pe = data[eval_session]
        mt = np.isin(gt, gestures) & train_mask_fn(tt)
        me = np.isin(ge, gestures) & eval_mask_fn(te)
        yt = np.array([lut[g] for g in gt[mt]])
        ye = np.array([lut[g] for g in ge[me]])
        model, mean, std = train.train_mlp(xt[mt], yt, len(gestures))
        pred, conf = train.predict(model, mean, std, xe[me])
        out = train.summarise(ye, pred, conf, pe[me], len(gestures))
        out["n_train_windows"] = int(mt.sum())
        return out

    everything = lambda t: np.ones(len(t), dtype=bool)  # noqa: E731
    all17 = list(range(1, 18))
    six_names = list(train.SIX_GESTURES)
    six = [train.SIX_GESTURES[n] for n in six_names]

    report = {
        "note": "Sessions 1 and 2 only. Session 3 was not read.",
        "model": {"hidden": list(train.HIDDEN), "epochs": train.EPOCHS, "seed": 0},
        "six_gesture_names": six_names,
        "six_gesture_numbers": six,
        "all17_cross_day_s1_to_s2": run(everything, everything, 1, 2, all17),
        "six_cross_day_s1_to_s2": run(everything, everything, 1, 2, six),
        "six_cross_day_s2_to_s1": run(everything, everything, 2, 1, six),
        "six_within_session_s1": run(lambda t: t <= 5, lambda t: t >= 6, 1, 1, six),
    }
    os.makedirs(f"{VOL}/reports", exist_ok=True)
    with open(f"{VOL}/reports/first_numbers.json", "w") as f:
        json.dump(report, f, indent=1)
    volume.commit()
    return report


@app.local_entrypoint()
def main(skip_extract: bool = False):
    if not skip_extract:
        jobs = [(s, p) for s in SESSIONS for p in range(1, N_PARTICIPANTS + 1)]
        counts = list(extract.starmap(jobs))
        print(f"features: {len(counts)} recordings, {sum(counts)} windows")
    r = train_and_report.remote()
    names = r["six_gesture_names"]
    for key in ("all17_cross_day_s1_to_s2", "six_cross_day_s1_to_s2", "six_cross_day_s2_to_s1",
                "six_within_session_s1"):
        e = r[key]
        pa = e["participant_accuracy"]
        print(f"\n{key}: accuracy {e['accuracy']:.3f}, balanced {e['balanced_accuracy']:.3f}, "
              f"windows {e['n_windows']} (train {e['n_train_windows']})")
        print(f"  per participant: min {pa['min']:.3f}, p25 {pa['p25']:.3f}, "
              f"median {pa['median']:.3f}, max {pa['max']:.3f}")
        print(f"  confidence >= {e['confidence_floor']}: {e['share_above_floor']:.3f} of windows, "
              f"accuracy there {e['accuracy_above_floor']:.3f}, "
              f"wrong and confident {e['wrong_and_above_floor']:.3f} of all windows")
        if key.startswith("six"):
            print("  recall:", {n: round(v, 3) for n, v in zip(names, e["recall_per_class"])})
            print("  confusion (rows true, columns predicted):")
            for n, row in zip(names, e["confusion"]):
                print(f"    {n:11s}", row)
        else:
            print("  recall by gesture 1..17:", [round(v, 2) for v in e["recall_per_class"]])
