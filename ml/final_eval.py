"""The final evaluation of docs/ml-final-evaluation.md: one model per person, evaluated on a
session that is in no training set. numpy and `train` only (torch inside `train`): no Modal and
no file access, so the host tests can run it on synthetic data.

Rows, fixed by the protocol:
    headline    trained on session 1
    more_data   trained on sessions 1 and 2 (session 1 rows, then session 2 rows)
Both are evaluated on `eval_session`. Per person: seed = participant number,
`train.PER_USER_EPOCHS` epochs, as `per_user()` in ml/modal_train.py.
"""

import numpy as np

import dataset
import train

ROWS = {"headline": (1,), "more_data": (1, 2)}


def per_person_row(data, gestures, train_sessions, eval_session, participants, confirm=None,
                   epochs=None) -> dict:
    """One row. `data` is {(session, participant): (x, gesture, trial)}; `gestures` are GRABMyo
    numbers in class order. Returns `train.summarise` of the pooled predictions plus one entry
    per participant. Training sessions go through `dataset.require_session`, so session 3 can
    only ever be the evaluation session."""
    for s in train_sessions:
        dataset.require_session(s)
    dataset.require_evaluation_session(eval_session, confirm)
    epochs = train.PER_USER_EPOCHS if epochs is None else epochs
    n_classes = len(gestures)
    ys, ps, cs, gs = [], [], [], []
    each, n_train = {}, 0
    for p in participants:
        parts = [dataset.subset(data, (s, p), gestures) for s in train_sessions]
        xt = np.concatenate([x for x, _ in parts])
        yt = np.concatenate([y for _, y in parts])
        xe, ye = dataset.subset(data, (eval_session, p), gestures)
        model, mean, std = train.train_mlp(xt, yt, n_classes, seed=p, epochs=epochs)
        pred, conf = train.predict(model, mean, std, xe)
        m = train.confusion(ye, pred, n_classes)
        recall = m.diagonal() / np.maximum(m.sum(axis=1), 1)
        each[int(p)] = {
            "n_windows": int(len(ye)), "n_train_windows": int(len(yt)),
            "accuracy": float((pred == ye).mean()),
            "balanced_accuracy": float(recall.mean()),
            "recall_per_class": [float(r) for r in recall],
        }
        n_train += len(yt)
        ys.append(ye); ps.append(pred); cs.append(conf); gs.append(np.full(len(ye), p))
    out = train.summarise(*(np.concatenate(a) for a in (ys, ps, cs, gs)), n_classes)
    out["train_sessions"] = list(train_sessions)
    out["eval_session"] = eval_session
    out["n_train_windows"] = int(n_train)
    out["participants"] = each
    # True only in the dry run's code-path check; such a figure is not a result.
    out["evaluation_session_in_training_set"] = eval_session in train_sessions
    return out


def evaluate(data, gestures, eval_session, participants, confirm=None, epochs=None) -> dict:
    """Both rows of the protocol, in the order of ROWS."""
    return {name: per_person_row(data, gestures, sessions, eval_session, participants,
                                 confirm, epochs)
            for name, sessions in ROWS.items()}


def format_rows(rows: dict, names, named_participant: int) -> list:
    """The printed form of `evaluate`'s result (also after a trip through JSON): text lines."""
    out = []
    for key, v in rows.items():
        sessions = "+".join(str(s) for s in v["train_sessions"])
        out.append("")
        out.append(f"{key}: trained on session {sessions}, evaluated on session "
                   f"{v['eval_session']}, windows {v['n_windows']} "
                   f"(training windows {v['n_train_windows']})")
        if v["evaluation_session_in_training_set"]:
            out.append("  CODE-PATH CHECK ONLY: the evaluation session is in the training set; "
                       "not a result")
        pa = v["participant_accuracy"]
        # None when no window reaches the floor.
        above = "none" if v["accuracy_above_floor"] is None else f"{v['accuracy_above_floor']:.3f}"
        out.append(f"  accuracy {v['accuracy']:.3f}  balanced accuracy "
                   f"{v['balanced_accuracy']:.3f}")
        out.append(f"  per person: min {pa['min']:.3f} p25 {pa['p25']:.3f} "
                   f"median {pa['median']:.3f} max {pa['max']:.3f}")
        out.append(f"  confidence >= {v['confidence_floor']}: {v['share_above_floor']:.3f} of "
                   f"windows, accuracy there {above}, wrong and "
                   f"confident {v['wrong_and_above_floor']:.3f} of all windows")
        out.append("  recall: " + ", ".join(f"{n} {x:.3f}"
                                            for n, x in zip(names, v["recall_per_class"])))
        out.append("  confusion (rows true, columns predicted):")
        for n, row in zip(names, v["confusion"]):
            out.append(f"    {n:16s} {row}")
        each = {int(p): e for p, e in v["participants"].items()}
        e = each[named_participant]
        out.append(f"  participant {named_participant}: windows {e['n_windows']}, accuracy "
                   f"{e['accuracy']:.4f}, balanced accuracy {e['balanced_accuracy']:.4f}, "
                   "recall " + ", ".join(f"{n} {x:.3f}"
                                         for n, x in zip(names, e["recall_per_class"])))
        out.append("  accuracy by participant: "
                   + ", ".join(f"{p}: {each[p]['accuracy']:.3f}" for p in sorted(each)))
        low = [p for p in sorted(each) if each[p]["accuracy"] < 0.8]
        out.append(f"  below 0.8: {len(low)} of {len(each)}: "
                   + ", ".join(f"{p}: {each[p]['accuracy']:.3f}" for p in low))
    return out
