"""The final evaluation on session 3, and its dry run on session 2 (Modal, CPU only).

Protocol and results: docs/ml-final-evaluation.md. This is the only file that may read
session 3, and only through `final` and, for the addition (the exported weights of
common/model.h, no training), `exported_final`. Each is run once and refuses when its report
exists.

Reads `emg/s<session>_p<n>.emg` of the evaluation session and the stored training features
(`features/`, sessions 1 and 2) from the Volume `steadyhand`. Writes the evaluation session's
features to `final_eval/<folder>/` and the report to `reports/`.

Run from the repository root:
    modal run ml/modal_final_eval.py::dry_run --save build/ml/final_eval_dry_run.json
    modal run ml/modal_final_eval.py::final --confirm session-3-once \
        --save build/ml/final_evaluation.json
The addition:
    modal run ml/modal_final_eval.py::exported_dry_run \
        --save build/ml/final_eval_exported_dry_run.json
    modal run ml/modal_final_eval.py::exported_final --confirm session-3-once \
        --save build/ml/final_evaluation_exported.json
"""

import json
import os
import sys

import modal

ML_DIR = os.path.dirname(os.path.abspath(__file__))
# ml/ next to this file on the host, /root/sh_ml (see `image`) inside a container.
for _path in (ML_DIR, "/root/sh_ml"):
    if _path not in sys.path:
        sys.path.insert(0, _path)

import dataset  # noqa: E402  (numpy only)

VOL = "/vol"
N_PARTICIPANTS = 43
NAMED_PARTICIPANT = 18          # the person whose session 1 model is common/model.h
DRY_RUN_SESSION = dataset.SESSIONS[-1]
# First row of docs/ml-evaluation.md, which the dry run must reproduce.
DRY_RUN_WINDOWS = 175182
DRY_RUN_ACCURACY = "0.828"
EXTRACT_CPU, EXTRACT_MB = 1.0, 2048
EVAL_CPU, EVAL_MB = 8.0, 8192
# The addition: common/model.h on the named participant. Its dry run must give the figure in
# the header's comment.
EXPORTED_TRAIN_SESSION = dataset.SESSIONS[0]
EXPORTED_DRY_RUN_WINDOWS = 4074
EXPORTED_DRY_RUN_CORRECT = 4042
EXPORTED_DRY_RUN_ACCURACY = "0.9921"
EXPORTED_CPU, EXPORTED_MB = 1.0, 2048
EXPORTED_ARRAYS = ("kMean", "kStd", "kW1", "kB1", "kW2", "kB2", "kW3", "kB3")

app = modal.App("steadyhand-final-eval")
volume = modal.Volume.from_name("steadyhand")
# The image of ml/modal_train.py, same pins.
image = (
    modal.Image.debian_slim(python_version="3.12")
    .pip_install("numpy==2.1.3", "torch==2.5.1", index_url="https://download.pytorch.org/whl/cpu",
                 extra_index_url="https://pypi.org/simple")
    .add_local_dir(ML_DIR, remote_path="/root/sh_ml", ignore=["__pycache__", "*.pyc"])
)


def _is_final(session) -> bool:
    return session == dataset.FINAL_SESSION


def _folder(session) -> str:
    return f"{VOL}/final_eval/" + ("features" if _is_final(session) else "dry_run_features")


def _report_path(session) -> str:
    return f"{VOL}/reports/" + ("final_evaluation.json" if _is_final(session)
                                else "final_eval_dry_run.json")


def _now() -> str:
    from datetime import datetime, timezone

    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def _refuse_second_run(session) -> None:
    if _is_final(session) and os.path.exists(_report_path(session)):
        raise RuntimeError("the final evaluation has been run: its report exists; it is run once")


@app.function(image=image, volumes={VOL: volume}, cpu=EXTRACT_CPU, memory=EXTRACT_MB,
              timeout=900, max_containers=10)
def extract_eval(session: int, participant: int, confirm: str = "") -> dict:
    """Features of one recording of the evaluation session, as `extract` in modal_train.py,
    into the final evaluation's own folder."""
    import numpy as np

    from emg_format import read_emg

    dataset.require_evaluation_session(session, confirm)
    _refuse_second_run(session)
    start = _now()
    name = f"s{session}_p{participant}"
    header, samples = read_emg(f"{VOL}/emg/{name}.emg")
    with open(f"{VOL}/emg/{name}.json") as f:
        meta = json.load(f)
    if meta["session"] != session or meta["participant"] != participant:
        raise RuntimeError(f"{name}: sidecar names session {meta['session']}, participant "
                           f"{meta['participant']}")
    x, gesture, trial = dataset.recording_features(samples, meta["segments"],
                                                   header.sample_rate_hz)
    os.makedirs(_folder(session), exist_ok=True)
    np.savez(f"{_folder(session)}/{name}.npz", x=x, gesture=gesture, trial=trial)
    volume.commit()
    return {"participant": participant, "windows": int(x.shape[0]), "start": start,
            "end": _now(), "task": os.environ.get("MODAL_TASK_ID", "")}


@app.function(image=image, volumes={VOL: volume}, cpu=EVAL_CPU, memory=EVAL_MB, timeout=7200)
def evaluate_job(session: int, confirm: str = "", extraction: list = ()) -> dict:
    """Both rows of the protocol for evaluation session `session`. Training rows come from the
    stored features of sessions 1 and 2; the evaluation rows from `extract_eval`'s folder."""
    import numpy as np
    import torch

    import final_eval
    import train

    dataset.require_evaluation_session(session, confirm)
    torch.set_num_threads(int(EVAL_CPU))
    start = _now()
    volume.reload()
    _refuse_second_run(session)
    participants = list(range(1, N_PARTICIPANTS + 1))
    data = {}
    for s in dataset.SESSIONS:
        dataset.require_session(s)
        for p in participants:
            d = np.load(f"{VOL}/features/s{s}_p{p}.npz")
            data[(s, p)] = (d["x"], d["gesture"], d["trial"])
    # Every recording of the evaluation session must load before any metric is computed.
    differing = []
    for p in participants:
        d = np.load(f"{_folder(session)}/s{session}_p{p}.npz")
        fresh = (d["x"], d["gesture"], d["trial"])
        if (session, p) in data and not all(
                a.dtype == b.dtype and np.array_equal(a, b)
                for a, b in zip(fresh, data[(session, p)])):
            differing.append(p)
        data[(session, p)] = fresh
    if differing:
        raise RuntimeError(f"dry run: features extracted again differ from the stored ones for "
                           f"participants {differing}")

    names = list(train.GESTURES)
    gestures = list(train.GESTURES.values())
    rows = final_eval.evaluate(data, gestures, session, participants, confirm)
    report = {
        "note": ("Final evaluation: session 3 read as the evaluation session only."
                 if _is_final(session) else
                 "Dry run: session 2 in place of session 3. Session 3 was not read."),
        "eval_session": session,
        "dry_run": not _is_final(session),
        "features_equal_to_stored": None if _is_final(session) else True,
        "gesture_names": names,
        "gesture_numbers": gestures,
        "named_participant": NAMED_PARTICIPANT,
        "model": {"hidden": list(train.HIDDEN), "epochs": train.PER_USER_EPOCHS,
                  "seed": "participant number", "batch": train.BATCH,
                  "learning_rate": train.LEARNING_RATE},
        "versions": {"torch": torch.__version__, "numpy": np.__version__,
                     "python": sys.version.split()[0]},
        "rows": rows,
        "extraction": {"cpu": EXTRACT_CPU, "memory_mb": EXTRACT_MB, "calls": list(extraction)},
        "evaluation": {"cpu": EVAL_CPU, "memory_mb": EVAL_MB, "start": start, "end": _now(),
                       "task": os.environ.get("MODAL_TASK_ID", "")},
    }
    os.makedirs(f"{VOL}/reports", exist_ok=True)
    with open(_report_path(session), "w") as f:
        json.dump(report, f, indent=1)
    volume.commit()
    return report


def _seconds(start: str, end: str) -> float:
    from datetime import datetime

    return (datetime.fromisoformat(end) - datetime.fromisoformat(start)).total_seconds()


def _run(session: int, confirm: str, save: str) -> dict:
    import final_eval

    dataset.require_evaluation_session(session, confirm)
    started = _now()
    extraction = list(extract_eval.starmap(
        [(session, p, confirm) for p in range(1, N_PARTICIPANTS + 1)]))
    r = evaluate_job.remote(session, confirm, extraction)
    r["local"] = {"start": started, "end": _now(), "app_id": app.app_id or ""}
    # Saved before anything is printed: the figures exist once, whatever the printing does.
    if save:
        os.makedirs(os.path.dirname(save) or ".", exist_ok=True)
        with open(save, "w") as f:
            json.dump(r, f, indent=1)
    calls = r["extraction"]["calls"]
    extract_s = sum(_seconds(c["start"], c["end"]) for c in calls)
    eval_s = _seconds(r["evaluation"]["start"], r["evaluation"]["end"])
    print(r["note"])
    print(f"app {r['local']['app_id']}  started {started}  ended {r['local']['end']} (UTC)")
    print(f"extraction: {len(calls)} recordings, {sum(c['windows'] for c in calls)} windows, "
          f"{extract_s / 60:.1f} container-minutes at {EXTRACT_CPU:g} CPU / {EXTRACT_MB} MB "
          f"({len({c['task'] for c in calls})} containers)")
    print(f"evaluation: {r['evaluation']['start']} to {r['evaluation']['end']}, "
          f"{eval_s / 60:.1f} container-minutes at {EVAL_CPU:g} CPU / {EVAL_MB} MB, "
          f"task {r['evaluation']['task']}")
    print(f"torch {r['versions']['torch']}, numpy {r['versions']['numpy']}, "
          f"{r['model']['epochs']} epochs, seed = participant number")
    for line in final_eval.format_rows(r["rows"], r["gesture_names"], NAMED_PARTICIPANT):
        print(line)
    if save:
        print("saved", save)
    return r


@app.local_entrypoint()
def dry_run(save: str = ""):
    """modal run ml/modal_final_eval.py::dry_run [--save build/ml/final_eval_dry_run.json]
    Session 2 in place of session 3. Must reproduce the first row of docs/ml-evaluation.md."""
    r = _run(DRY_RUN_SESSION, "", save)
    v = r["rows"]["headline"]
    ok = (v["n_windows"] == DRY_RUN_WINDOWS and f"{v['accuracy']:.3f}" == DRY_RUN_ACCURACY
          and r["features_equal_to_stored"] is True)
    print(f"\nDRY RUN {'PASS' if ok else 'FAIL'}: headline windows {v['n_windows']} (expected "
          f"{DRY_RUN_WINDOWS}), accuracy {v['accuracy']:.4f} (expected {DRY_RUN_ACCURACY}), "
          f"features equal to the stored ones: {r['features_equal_to_stored']}")
    if not ok:
        raise SystemExit(1)


@app.local_entrypoint()
def final(confirm: str = "", save: str = ""):
    """modal run ml/modal_final_eval.py::final --confirm session-3-once [--save ...]
    The one read of session 3. Run once."""
    if confirm != dataset.FINAL_CONFIRM:
        raise SystemExit(f"refused: this reads session 3, once. Pass --confirm "
                         f"{dataset.FINAL_CONFIRM} after the dry run has passed.")
    _run(dataset.FINAL_SESSION, confirm, save)


# --- the addition: the exported weights, no training ------------------------------------------

def _exported_features_path(session) -> str:
    """The one evaluation file of the addition: what T3e's `extract_eval` wrote for the final
    session, the stored training-job features for the dry run."""
    name = f"s{session}_p{NAMED_PARTICIPANT}.npz"
    return f"{_folder(session)}/{name}" if _is_final(session) else f"{VOL}/features/{name}"


def _exported_report_path(session) -> str:
    return f"{VOL}/reports/" + ("final_evaluation_exported.json" if _is_final(session)
                                else "final_eval_exported_dry_run.json")


def _refuse_second_exported_run(session) -> None:
    if _is_final(session) and os.path.exists(_exported_report_path(session)):
        raise RuntimeError("the exported weights have been evaluated on the final session: the "
                           "report exists; it is run once")


def _pack_header(header: dict) -> dict:
    """A header as `export_model.read_header()` gives it, in a form that does not depend on the
    numpy version at either end: arrays as little-endian bytes with type and shape."""
    out = {k: header[k] for k in ("kParticipant", "kTrainSession", "kClassNames",
                                  "kClassGrabmyo", "kWeightsSha256")}
    for k in EXPORTED_ARRAYS:
        a = header[k]
        dtype = {"float32": "<f4", "float64": "<f8"}[str(a.dtype)]
        out[k] = {"dtype": dtype, "shape": list(a.shape), "data": a.astype(dtype).tobytes()}
    return out


def _unpack_header(packed: dict) -> dict:
    import numpy as np

    out = dict(packed)
    for k in EXPORTED_ARRAYS:
        a = packed[k]
        out[k] = np.frombuffer(a["data"], dtype=a["dtype"]).reshape(a["shape"]).copy()
    return out


@app.function(image=image, volumes={VOL: volume}, cpu=EXPORTED_CPU, memory=EXPORTED_MB,
              timeout=900)
def exported_job(session: int, packed: dict, confirm: str = "") -> dict:
    """The header's model on the named participant's windows of `session`. No training. Opens
    one evaluation file."""
    import numpy as np

    import export_model
    import final_eval
    import train

    dataset.require_evaluation_session(session, confirm)
    start = _now()
    volume.reload()
    _refuse_second_exported_run(session)
    model = _unpack_header(packed)
    if model["kParticipant"] != NAMED_PARTICIPANT or \
            model["kTrainSession"] != EXPORTED_TRAIN_SESSION:
        raise RuntimeError(f"the header is for participant {model['kParticipant']}, training "
                           f"session {model['kTrainSession']}; expected {NAMED_PARTICIPANT} "
                           f"and {EXPORTED_TRAIN_SESSION}")
    sha = export_model.weights_sha256(model)
    if sha != model["kWeightsSha256"]:
        raise RuntimeError(f"the weights received hash to {sha}, the header says "
                           f"{model['kWeightsSha256']}")
    names = list(train.GESTURES)
    gestures = list(train.GESTURES.values())
    d = np.load(_exported_features_path(session))
    data = {(session, NAMED_PARTICIPANT): (d["x"], d["gesture"], d["trial"])}
    row = final_eval.exported_row(model, data, gestures, session, NAMED_PARTICIPANT, confirm)
    report = {
        "note": ("Addition: the exported weights on session 3, the evaluation session; one "
                 "stored feature file read; nothing trained."
                 if _is_final(session) else
                 "Addition, dry run: the exported weights on session 2 in place of session 3. "
                 "Session 3 was not read."),
        "eval_session": session,
        "dry_run": not _is_final(session),
        "participant": NAMED_PARTICIPANT,
        "features_file": _exported_features_path(session)[len(VOL) + 1:],
        "features_dtype": str(d["x"].dtype),
        "gesture_names": names,
        "gesture_numbers": gestures,
        "header": {"kParticipant": model["kParticipant"],
                   "kTrainSession": model["kTrainSession"],
                   "kWeightsSha256": model["kWeightsSha256"],
                   "weights_sha256_of_received_arrays": sha},
        "forward_pass": "numpy float32, row by row (final_eval.exported_scores); no torch",
        "versions": {"numpy": np.__version__, "python": sys.version.split()[0]},
        "row": row,
        "evaluation": {"cpu": EXPORTED_CPU, "memory_mb": EXPORTED_MB, "start": start,
                       "end": _now(), "task": os.environ.get("MODAL_TASK_ID", "")},
    }
    os.makedirs(f"{VOL}/reports", exist_ok=True)
    with open(_exported_report_path(session), "w") as f:
        json.dump(report, f, indent=1)
    volume.commit()
    return report


def _run_exported(session: int, confirm: str, save: str) -> dict:
    import export_model

    dataset.require_evaluation_session(session, confirm)
    started = _now()
    # The header is read here, on the host: the image carries ml/ only.
    r = exported_job.remote(session, _pack_header(export_model.read_header()), confirm)
    r["local"] = {"start": started, "end": _now(), "app_id": app.app_id or ""}
    # Saved before anything is printed: the figures exist once, whatever the printing does.
    if save:
        os.makedirs(os.path.dirname(save) or ".", exist_ok=True)
        with open(save, "w") as f:
            json.dump(r, f, indent=1)
    v, e = r["row"], r["evaluation"]
    above = "none" if v["accuracy_above_floor"] is None else f"{v['accuracy_above_floor']:.3f}"
    print(r["note"])
    print(f"app {r['local']['app_id']}  started {started}  ended {r['local']['end']} (UTC)")
    print(f"evaluation: {e['start']} to {e['end']}, {_seconds(e['start'], e['end']):.0f} s at "
          f"{EXPORTED_CPU:g} CPU / {EXPORTED_MB} MB, task {e['task']}")
    print(f"numpy {r['versions']['numpy']}, python {r['versions']['python']}; "
          f"{r['forward_pass']}")
    print(f"header: participant {r['header']['kParticipant']}, training session "
          f"{r['header']['kTrainSession']}, kWeightsSha256 {r['header']['kWeightsSha256']}")
    print(f"file {r['features_file']} ({r['features_dtype']}): participant {r['participant']}, "
          f"session {r['eval_session']}, windows {v['n_windows']}")
    print(f"  accuracy {v['accuracy']:.4f} ({sum(c[i] for i, c in enumerate(v['confusion']))} "
          f"correct)  balanced accuracy {v['balanced_accuracy']:.4f}")
    print(f"  confidence >= {v['confidence_floor']}: {v['share_above_floor']:.3f} of windows, "
          f"accuracy there {above}, wrong and confident {v['wrong_and_above_floor']:.3f} of "
          "all windows")
    print("  recall: " + ", ".join(f"{n} {x:.3f}"
                                   for n, x in zip(r["gesture_names"], v["recall_per_class"])))
    print("  confusion (rows true, columns predicted):")
    for n, row in zip(r["gesture_names"], v["confusion"]):
        print(f"    {n:16s} {row}")
    if save:
        print("saved", save)
    return r


@app.local_entrypoint()
def exported_dry_run(save: str = ""):
    """modal run ml/modal_final_eval.py::exported_dry_run [--save ...]
    Session 2 in place of session 3. Must give the figure in the comment of common/model.h."""
    v = _run_exported(DRY_RUN_SESSION, "", save)["row"]
    correct = sum(c[i] for i, c in enumerate(v["confusion"]))
    ok = (v["n_windows"] == EXPORTED_DRY_RUN_WINDOWS and correct == EXPORTED_DRY_RUN_CORRECT
          and f"{v['accuracy']:.4f}" == EXPORTED_DRY_RUN_ACCURACY)
    print(f"\nEXPORTED DRY RUN {'PASS' if ok else 'FAIL'}: windows {v['n_windows']} (expected "
          f"{EXPORTED_DRY_RUN_WINDOWS}), correct {correct} (expected "
          f"{EXPORTED_DRY_RUN_CORRECT}), accuracy {v['accuracy']:.4f} (expected "
          f"{EXPORTED_DRY_RUN_ACCURACY})")
    if not ok:
        raise SystemExit(1)


@app.local_entrypoint()
def exported_final(confirm: str = "", save: str = ""):
    """modal run ml/modal_final_eval.py::exported_final --confirm session-3-once [--save ...]
    The addition's one read of session 3: one stored feature file. Run once."""
    if confirm != dataset.FINAL_CONFIRM:
        raise SystemExit(f"refused: this reads session 3 a second and last time. Pass --confirm "
                         f"{dataset.FINAL_CONFIRM} after the exported dry run has passed.")
    _run_exported(dataset.FINAL_SESSION, confirm, save)
