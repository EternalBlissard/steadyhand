"""The final evaluation on session 3, and its dry run on session 2 (Modal, CPU only).

Protocol and results: docs/ml-final-evaluation.md. This is the only file that may read
session 3, and only through `final`. It is run once; `final` refuses when its report exists.

Reads `emg/s<session>_p<n>.emg` of the evaluation session and the stored training features
(`features/`, sessions 1 and 2) from the Volume `steadyhand`. Writes the evaluation session's
features to `final_eval/<folder>/` and the report to `reports/`.

Run from the repository root:
    modal run ml/modal_final_eval.py::dry_run --save build/ml/final_eval_dry_run.json
    modal run ml/modal_final_eval.py::final --confirm session-3-once \
        --save build/ml/final_evaluation.json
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
