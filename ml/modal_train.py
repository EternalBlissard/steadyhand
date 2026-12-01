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


def _ml():
    """numpy and the training module, inside a container."""
    import sys

    if "/root/sh_ml" not in sys.path:
        sys.path.insert(0, "/root/sh_ml")
    import numpy as np

    import train

    return np, train


def load_features(sessions=SESSIONS) -> dict:
    """{(session, participant): (x, gesture, trial)}. Opens sessions 1 and 2 only."""
    np, _ = _ml()
    data = {}
    for s in sessions:
        assert s in SESSIONS, "session 3 is the untouched test set"
        for part in range(1, N_PARTICIPANTS + 1):
            d = np.load(f"{VOL}/features/s{s}_p{part}.npz")
            data[(s, part)] = (d["x"], d["gesture"], d["trial"])
    return data


def subset(data, key, gestures, trial_ok=None):
    """Windows of one recording for `gestures` (GRABMyo numbers, class order) -> (x, y)."""
    np, _ = _ml()
    x, g, t = data[key]
    m = np.isin(g, gestures)
    if trial_ok is not None:
        m &= trial_ok(t)
    lut = {gg: i for i, gg in enumerate(gestures)}
    return x[m], np.array([lut[v] for v in g[m]])


def pooled(data, gestures, tr, ev):
    """One model for everybody: train on session `tr`, evaluate on session `ev`."""
    np, train = _ml()
    xt, yt = zip(*[subset(data, (tr, p), gestures) for p in range(1, N_PARTICIPANTS + 1)])
    model, mean, std = train.train_mlp(np.concatenate(xt), np.concatenate(yt), len(gestures))
    ys, ps, cs, gs = [], [], [], []
    for p in range(1, N_PARTICIPANTS + 1):
        xe, ye = subset(data, (ev, p), gestures)
        pred, conf = train.predict(model, mean, std, xe)
        ys.append(ye); ps.append(pred); cs.append(conf); gs.append(np.full(len(ye), p))
    return train.summarise(*(np.concatenate(a) for a in (ys, ps, cs, gs)), len(gestures))


def per_user(data, gestures, train_key, eval_key, train_ok=None, eval_ok=None):
    """One model per participant, seed = participant number.
    train_key / eval_key: functions participant -> (session, participant)."""
    np, train = _ml()
    ys, ps, cs, gs = [], [], [], []
    for p in range(1, N_PARTICIPANTS + 1):
        xt, yt = subset(data, train_key(p), gestures, train_ok)
        xe, ye = subset(data, eval_key(p), gestures, eval_ok)
        model, mean, std = train.train_mlp(xt, yt, len(gestures), seed=p,
                                           epochs=train.PER_USER_EPOCHS)
        pred, conf = train.predict(model, mean, std, xe)
        ys.append(ye); ps.append(pred); cs.append(conf); gs.append(np.full(len(ye), p))
    return train.summarise(*(np.concatenate(a) for a in (ys, ps, cs, gs)), len(gestures))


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
    six_names = list(train.GESTURES)
    six = list(train.GESTURES.values())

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


@app.function(image=image, volumes={VOL: volume}, cpu=8.0, memory=8192, timeout=3600)
def per_user_and_gesture_sets() -> dict:
    """Two follow-up questions, sessions 1 and 2 only:
    A. one model per participant (train on their day 1, test on their day 2)
    B. replacing the key grip, which the pooled model confuses with hand close
    """
    import torch

    _, train = _ml()
    torch.set_num_threads(8)
    volume.reload()
    data = load_features()

    report = {"note": "Sessions 1 and 2 only. Session 3 was not read.",
              "per_user_epochs": train.PER_USER_EPOCHS, "sets": {}}
    for name, gestures in train.GESTURE_SETS.items():
        report["sets"][name] = {
            "gestures": gestures,
            "pooled_s1_to_s2": pooled(data, gestures, 1, 2),
            "per_user_s1_to_s2": per_user(data, gestures, lambda p: (1, p), lambda p: (2, p)),
            "per_user_s2_to_s1": per_user(data, gestures, lambda p: (2, p), lambda p: (1, p)),
            "per_user_within_s1": per_user(data, gestures, lambda p: (1, p), lambda p: (1, p),
                                           lambda t: t <= 5, lambda t: t >= 6),
        }
    os.makedirs(f"{VOL}/reports", exist_ok=True)
    with open(f"{VOL}/reports/per_user_and_gesture_sets.json", "w") as f:
        json.dump(report, f, indent=1)
    volume.commit()
    return report


@app.function(image=image, volumes={VOL: volume}, cpu=8.0, memory=8192, timeout=3600)
def per_person_report() -> dict:
    """The decided configuration: `train.GESTURES`, one model per participant.
    Sessions 1 and 2 only."""
    import torch

    _, train = _ml()
    torch.set_num_threads(8)
    volume.reload()
    data = load_features()
    assert all(s in SESSIONS for s, _ in data)
    names = list(train.GESTURES)
    gestures = list(train.GESTURES.values())

    report = {
        "note": "Sessions 1 and 2 only. Session 3 was not read.",
        "gesture_names": names,
        "gesture_numbers": gestures,
        "model": {"hidden": list(train.HIDDEN)},
        "per_person": {"epochs": train.PER_USER_EPOCHS, "seed": "participant number"},
        "pooled": {"epochs": train.EPOCHS, "seed": 0},
        "evaluations": {
            "per_person_s1_to_s2": per_user(data, gestures, lambda p: (1, p), lambda p: (2, p)),
            "per_person_s2_to_s1": per_user(data, gestures, lambda p: (2, p), lambda p: (1, p)),
            "per_person_within_s1": per_user(data, gestures, lambda p: (1, p), lambda p: (1, p),
                                             lambda t: t <= 5, lambda t: t >= 6),
            "pooled_s1_to_s2": pooled(data, gestures, 1, 2),
        },
    }
    os.makedirs(f"{VOL}/reports", exist_ok=True)
    with open(f"{VOL}/reports/per_person.json", "w") as f:
        json.dump(report, f, indent=1)
    volume.commit()
    return report


@app.function(image=image, volumes={VOL: volume}, cpu=2.0, memory=2048, timeout=1800)
def export_weights(participant: int, session: int) -> dict:
    """Train the model that ships for one participant and return its arrays.

    The per-person convention of `per_user()`: `train.GESTURES`, every window of `session`,
    seed = participant number, `PER_USER_EPOCHS`. Evaluated on the other session of the same
    person. Opens two feature files only; session 3 is never read."""
    import torch

    np, train = _ml()
    other = {1: 2, 2: 1}.get(session)
    assert session in SESSIONS and other in SESSIONS, "session 3 is the untouched test set"
    torch.set_num_threads(2)
    volume.reload()
    data = {}
    for s in (session, other):
        d = np.load(f"{VOL}/features/s{s}_p{participant}.npz")
        data[(s, participant)] = (d["x"], d["gesture"], d["trial"])
    names = list(train.GESTURES)
    gestures = list(train.GESTURES.values())
    xt, yt = subset(data, (session, participant), gestures)
    xe, ye = subset(data, (other, participant), gestures)
    model, mean, std = train.train_mlp(xt, yt, len(gestures), seed=participant,
                                       epochs=train.PER_USER_EPOCHS)
    pred, _ = train.predict(model, mean, std, xe)
    layers = [m for m in model if isinstance(m, torch.nn.Linear)]
    assert [tuple(m.weight.shape) for m in layers] == [
        (train.HIDDEN[0], xt.shape[1]), (train.HIDDEN[1], train.HIDDEN[0]),
        (len(gestures), train.HIDDEN[1])]
    out = {
        "participant": participant, "train_session": session, "eval_session": other,
        "seed": participant, "epochs": train.PER_USER_EPOCHS,
        "torch_version": torch.__version__, "numpy_version": np.__version__,
        "gesture_names": names, "gesture_numbers": gestures,
        "n_train_windows": int(len(yt)), "n_eval_windows": int(len(ye)),
        "accuracy": float((pred == ye).mean()),
        "mean": np.asarray(mean, dtype=np.float64).tobytes(),
        "std": np.asarray(std, dtype=np.float64).tobytes(),
    }
    for i, m in enumerate(layers, start=1):
        out[f"w{i}"] = m.weight.detach().numpy().astype("<f4").tobytes()
        out[f"b{i}"] = m.bias.detach().numpy().astype("<f4").tobytes()
    return out


@app.local_entrypoint()
def export(participant: int = 18, session: int = 1, save: str = ""):
    """modal run ml/modal_train.py::export [--participant 18 --session 1]
    Saves build/ml/model_p<participant>.npz for ml/export_model.py."""
    import numpy as np

    r = export_weights.remote(participant, session)
    save = save or os.path.join("build", "ml", f"model_p{participant}.npz")
    n_in = len(r["mean"]) // 8
    h1, h2, n_out = len(r["b1"]) // 4, len(r["b2"]) // 4, len(r["b3"]) // 4
    f4 = lambda key, shape: np.frombuffer(r[key], dtype="<f4").reshape(shape)  # noqa: E731
    os.makedirs(os.path.dirname(save) or ".", exist_ok=True)
    np.savez(
        save,
        w1=f4("w1", (h1, n_in)), b1=f4("b1", (h1,)), w2=f4("w2", (h2, h1)), b2=f4("b2", (h2,)),
        w3=f4("w3", (n_out, h2)), b3=f4("b3", (n_out,)),
        mean=np.frombuffer(r["mean"], dtype="<f8"), std=np.frombuffer(r["std"], dtype="<f8"),
        participant=r["participant"], train_session=r["train_session"],
        eval_session=r["eval_session"], seed=r["seed"], epochs=r["epochs"],
        torch_version=r["torch_version"], accuracy=r["accuracy"],
        n_train_windows=r["n_train_windows"], n_eval_windows=r["n_eval_windows"],
        gesture_names=np.array(r["gesture_names"]), gesture_numbers=np.array(r["gesture_numbers"]),
    )
    print("Sessions 1 and 2 only. Session 3 was not read.")
    print(f"participant {r['participant']}: trained on session {r['train_session']} "
          f"({r['n_train_windows']} windows), seed {r['seed']}, {r['epochs']} epochs, "
          f"torch {r['torch_version']}")
    print(f"accuracy on session {r['eval_session']}: {r['accuracy']:.4f} "
          f"({r['n_eval_windows']} windows)")
    print("saved", save)


@app.local_entrypoint()
def per_person(save: str = ""):
    """modal run ml/modal_train.py::per_person [--save build/ml/per_person.json]"""
    r = per_person_report.remote()
    names = r["gesture_names"]
    print(r["note"])
    print("gestures:", dict(zip(names, r["gesture_numbers"])))
    print(f"per person: {r['per_person']['epochs']} epochs, seed = participant number; "
          f"pooled: {r['pooled']['epochs']} epochs, seed {r['pooled']['seed']}")
    for key, v in r["evaluations"].items():
        pa = v["participant_accuracy"]
        print(f"{key:21s} acc {v['accuracy']:.3f}  per person min {pa['min']:.3f} "
              f"p25 {pa['p25']:.3f} median {pa['median']:.3f} max {pa['max']:.3f}  "
              f"conf>={v['confidence_floor']}: {v['share_above_floor']:.3f} of windows, acc there "
              f"{v['accuracy_above_floor']:.3f}, wrong+confident {v['wrong_and_above_floor']:.3f}  "
              f"windows {v['n_windows']}")
    e = r["evaluations"]["per_person_s1_to_s2"]
    print("per_person_s1_to_s2 recall:",
          {n: round(x, 3) for n, x in zip(names, e["recall_per_class"])})
    print("per_person_s1_to_s2 confusion (rows true, columns predicted):")
    for n, row in zip(names, e["confusion"]):
        print(f"  {n:16s}", row)
    each = {int(p): a for p, a in e["participant_accuracy_each"].items()}
    print("per_person_s1_to_s2 accuracy by participant:",
          {p: round(a, 3) for p, a in sorted(each.items())})
    print("per_person_s1_to_s2 participants below 0.8:",
          {p: round(a, 3) for p, a in sorted(each.items()) if a < 0.8})
    if save:
        os.makedirs(os.path.dirname(save) or ".", exist_ok=True)
        with open(save, "w") as f:
            json.dump(r, f, indent=1)
        print("saved", save)


@app.local_entrypoint()
def followup():
    """modal run ml/modal_train.py::followup"""
    r = per_user_and_gesture_sets.remote()
    for name, e in r["sets"].items():
        print(f"\n{name}  {e['gestures']}")
        for key in ("pooled_s1_to_s2", "per_user_s1_to_s2", "per_user_s2_to_s1",
                    "per_user_within_s1"):
            v = e[key]
            pa = v["participant_accuracy"]
            print(f"  {key:20s} acc {v['accuracy']:.3f}  per person min {pa['min']:.3f} "
                  f"p25 {pa['p25']:.3f} median {pa['median']:.3f} max {pa['max']:.3f}  "
                  f"conf>=0.6: {v['share_above_floor']:.2f} of windows, acc there "
                  f"{v['accuracy_above_floor']:.3f}, wrong+confident {v['wrong_and_above_floor']:.3f}")
        print("  per-user s1->s2 recall:",
              [round(x, 2) for x in e["per_user_s1_to_s2"]["recall_per_class"]])
        print("  per-user s1->s2 confusion:")
        for row in e["per_user_s1_to_s2"]["confusion"]:
            print("   ", row)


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
