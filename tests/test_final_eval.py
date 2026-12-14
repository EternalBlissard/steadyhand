"""ml/final_eval.py and the guards around session 3 (docs/ml-final-evaluation.md).
Synthetic data only; no recording of any session is opened. Modal is not imported:
ml/modal_final_eval.py is read as text."""
import ast
import json
import os
import sys

import numpy as np
import pytest

ROOT = os.path.join(os.path.dirname(__file__), "..")
sys.path.insert(0, os.path.join(ROOT, "ml"))

import dataset  # noqa: E402
import final_eval  # noqa: E402
import train  # noqa: E402

GESTURES = [17, 15, 4]          # three classes are enough here
CONFIRM = dataset.FINAL_CONFIRM
EPOCHS = 4


def recording(seed, shift=0.0, rows_per_class=40):
    """Feature rows shaped like features.py output; classes differ in level, `shift` moves a
    whole recording (another day). A fourth gesture is present and must be ignored."""
    rng = np.random.default_rng(seed)
    x, g, t = [], [], []
    for level, gesture in enumerate(GESTURES + [9]):
        x.append(rng.uniform(0.0, 20.0, size=(rows_per_class, 40)) + 60.0 * level + shift)
        g.append(np.full(rows_per_class, gesture, dtype=np.int16))
        t.append(np.arange(rows_per_class, dtype=np.int16) % 7 + 1)
    return np.concatenate(x).astype(np.float32), np.concatenate(g), np.concatenate(t)


def synthetic(participants=(5, 18), sessions=(1, 2, 3)):
    return {(s, p): recording(100 * s + p, shift=4.0 * s) for s in sessions for p in participants}


# --- guards --------------------------------------------------------------------------------

def test_session_3_only_with_the_confirmation_word():
    assert dataset.FINAL_SESSION == 3 and dataset.SESSIONS == (1, 2)
    dataset.require_evaluation_session(1)
    dataset.require_evaluation_session(2)
    dataset.require_evaluation_session(3, CONFIRM)
    for confirm in (None, "", "yes", True, "session-3"):
        with pytest.raises(ValueError, match="refused"):
            dataset.require_evaluation_session(3, confirm)
    for bad in (0, 4, -1, "3", 3.0, None):
        with pytest.raises(ValueError, match="refused"):
            dataset.require_evaluation_session(bad, CONFIRM)
    # The old guard does not know the word.
    with pytest.raises(ValueError, match="refused"):
        dataset.require_session(3)


def test_session_3_is_never_a_training_session():
    data = synthetic()
    for sessions in ((3,), (1, 3), (3, 2)):
        with pytest.raises(ValueError, match="refused"):
            final_eval.per_person_row(data, GESTURES, sessions, 2, [5], CONFIRM, EPOCHS)
    with pytest.raises(ValueError, match="refused"):
        final_eval.per_person_row(data, GESTURES, (1,), 3, [5], None, EPOCHS)
    assert final_eval.ROWS == {"headline": (1,), "more_data": (1, 2)}


def py_files(folder):
    return sorted(f for f in os.listdir(os.path.join(ROOT, folder)) if f.endswith(".py"))


def test_only_the_final_evaluation_files_know_the_exception():
    allowed = {"dataset.py", "final_eval.py", "modal_final_eval.py"}
    words = ("require_evaluation_session", "FINAL_SESSION", "FINAL_CONFIRM", "final_eval",
             "session-3-once")
    for folder in ("ml", "host", "common"):
        for name in py_files(folder):
            if folder == "ml" and name in allowed:
                continue
            with open(os.path.join(ROOT, folder, name)) as f:
                text = f.read()
            assert not [w for w in words if w in text], f"{folder}/{name}"


def modal_tree():
    with open(os.path.join(ROOT, "ml", "modal_final_eval.py")) as f:
        return ast.parse(f.read())


def functions(tree):
    return {n.name: n for n in ast.walk(tree) if isinstance(n, ast.FunctionDef)}


def calls(node):
    return {ast.unparse(n.func) for n in ast.walk(node) if isinstance(n, ast.Call)}


def test_modal_file_guards_every_reader():
    tree = modal_tree()
    fn = functions(tree)
    # Every function that takes a session checks it first, before any file is opened.
    for name in ("extract_eval", "evaluate_job", "_run"):
        body_calls = [ast.unparse(n.func) for n in ast.walk(fn[name]) if isinstance(n, ast.Call)]
        assert "dataset.require_evaluation_session" in body_calls, name
        guard = next(n.lineno for n in ast.walk(fn[name]) if isinstance(n, ast.Call)
                     and ast.unparse(n.func) == "dataset.require_evaluation_session")
        for n in ast.walk(fn[name]):
            if isinstance(n, ast.Call) and ast.unparse(n.func) in (
                    "read_emg", "open", "np.load", "extract_eval.starmap", "evaluate_job.remote"):
                assert n.lineno > guard, (name, ast.unparse(n))
    # Both remote functions refuse a second final run.
    assert "_refuse_second_run" in calls(fn["extract_eval"])
    assert "_refuse_second_run" in calls(fn["evaluate_job"])
    # The entry point `final` demands the word; the dry run cannot name session 3.
    assert "dataset.FINAL_CONFIRM" in ast.unparse(fn["final"].body[1].test)
    assert "FINAL" not in ast.unparse(fn["dry_run"])
    assigned = {ast.unparse(n.targets[0]): ast.unparse(n.value) for n in ast.walk(tree)
                if isinstance(n, ast.Assign) and len(n.targets) == 1}
    assert assigned["DRY_RUN_SESSION"] == "dataset.SESSIONS[-1]"
    # Training features come from the two training sessions only, through the old guard.
    assert "dataset.require_session" in calls(fn["evaluate_job"])
    # No literal 3 anywhere: session 3 is dataset.FINAL_SESSION or nothing.
    threes = [n.lineno for n in ast.walk(tree) if isinstance(n, ast.Constant)
              and type(n.value) is int and n.value == 3]
    assert not threes, threes
    # Windows come from the module, as in modal_train.py; the rows from final_eval.
    assert "dataset.recording_features" in calls(fn["extract_eval"])
    assert "final_eval.evaluate" in calls(fn["evaluate_job"])


def test_modal_file_uses_the_training_image_pins():
    def pins(name):
        with open(os.path.join(ROOT, "ml", name)) as f:
            tree = ast.parse(f.read())
        return [ast.unparse(n) for n in ast.walk(tree) if isinstance(n, ast.Call)
                and isinstance(n.func, ast.Attribute) and n.func.attr == "pip_install"
                and "torch" in ast.unparse(n)]
    a, b = pins("modal_train.py"), pins("modal_final_eval.py")
    assert len(a) == 1 and a == b


# --- the rows ------------------------------------------------------------------------------

def direct(data, train_keys, eval_key, seed):
    """The per_user() convention of ml/modal_train.py, written out."""
    parts = [dataset.subset(data, k, GESTURES) for k in train_keys]
    xt = np.concatenate([x for x, _ in parts])
    yt = np.concatenate([y for _, y in parts])
    xe, ye = dataset.subset(data, eval_key, GESTURES)
    model, mean, std = train.train_mlp(xt, yt, len(GESTURES), seed=seed, epochs=EPOCHS)
    pred, conf = train.predict(model, mean, std, xe)
    return ye, pred, conf


def test_rows_are_the_per_person_convention():
    pytest.importorskip("torch")
    data = synthetic()
    rows = final_eval.evaluate(data, GESTURES, 3, [5, 18], CONFIRM, EPOCHS)
    assert list(rows) == ["headline", "more_data"]

    for key, sessions in (("headline", (1,)), ("more_data", (1, 2))):
        row = rows[key]
        ys, ps, cs, gs = [], [], [], []
        for p in (5, 18):
            ye, pred, conf = direct(data, [(s, p) for s in sessions], (3, p), seed=p)
            ys.append(ye); ps.append(pred); cs.append(conf); gs.append(np.full(len(ye), p))
            e = row["participants"][p]
            assert e["n_windows"] == 120 and e["n_train_windows"] == 120 * len(sessions)
            assert e["accuracy"] == float((pred == ye).mean())
            m = train.confusion(ye, pred, 3)
            assert e["recall_per_class"] == [float(v) for v in m.diagonal() / m.sum(axis=1)]
            assert np.isclose(e["balanced_accuracy"], np.mean(e["recall_per_class"]))
        want = train.summarise(*(np.concatenate(a) for a in (ys, ps, cs, gs)), 3)
        for k, v in want.items():
            assert row[k] == v, (key, k)
        assert row["train_sessions"] == list(sessions) and row["eval_session"] == 3
        assert row["n_windows"] == 240 and row["n_train_windows"] == 240 * len(sessions)
        assert row["evaluation_session_in_training_set"] is False
        assert {p: e["accuracy"] for p, e in row["participants"].items()} == \
            row["participant_accuracy_each"]
    # The two rows are different models.
    assert rows["headline"]["confusion"] != rows["more_data"]["confusion"] or \
        rows["headline"]["share_above_floor"] != rows["more_data"]["share_above_floor"]


def test_evaluation_rows_do_not_reach_the_model():
    """Another evaluation session: the model, and so its output on fixed rows, is the same."""
    pytest.importorskip("torch")
    a = synthetic()
    b = dict(a)
    b[(2, 5)] = a[(3, 5)]                       # evaluate on session 2 holding other rows
    one = final_eval.per_person_row(a, GESTURES, (1,), 3, [5], CONFIRM, EPOCHS)
    two = final_eval.per_person_row(b, GESTURES, (1,), 2, [5], None, EPOCHS)
    for k in ("accuracy", "confusion", "share_above_floor", "recall_per_class"):
        assert one[k] == two[k]
    # A participant's model sees nobody else's rows.
    c = dict(a)
    c[(1, 18)] = recording(999, shift=300.0)
    three = final_eval.per_person_row(c, GESTURES, (1,), 3, [5, 18], CONFIRM, EPOCHS)
    both = final_eval.per_person_row(a, GESTURES, (1,), 3, [5, 18], CONFIRM, EPOCHS)
    assert three["participants"][5] == both["participants"][5] == one["participants"][5]


def test_dry_run_check_row_is_marked():
    pytest.importorskip("torch")
    rows = final_eval.evaluate(synthetic(sessions=(1, 2)), GESTURES, 2, [5, 18], None, EPOCHS)
    assert rows["headline"]["evaluation_session_in_training_set"] is False
    assert rows["more_data"]["evaluation_session_in_training_set"] is True
    text = "\n".join(final_eval.format_rows(rows, ["rest", "open", "pinch"], 18))
    assert text.count("CODE-PATH CHECK ONLY") == 1


def test_printed_form_survives_json():
    pytest.importorskip("torch")
    rows = final_eval.evaluate(synthetic(), GESTURES, 3, [5, 18], CONFIRM, EPOCHS)
    names = ["rest", "open", "pinch"]
    lines = final_eval.format_rows(rows, names, 18)
    assert lines == final_eval.format_rows(json.loads(json.dumps(rows)), names, 18)
    text = "\n".join(lines)
    h = rows["headline"]
    assert "headline: trained on session 1, evaluated on session 3, windows 240" in text
    assert "more_data: trained on session 1+2, evaluated on session 3, windows 240" in text
    assert f"accuracy {h['accuracy']:.3f}  balanced accuracy {h['balanced_accuracy']:.3f}" in text
    assert f"participant 18: windows 120, accuracy {h['participants'][18]['accuracy']:.4f}" in text
    assert "below 0.8:" in text and "of 2" in text
    # No window at the confidence floor: said in words.
    none = json.loads(json.dumps(rows))
    none["headline"]["accuracy_above_floor"] = None
    assert "accuracy there none" in "\n".join(final_eval.format_rows(none, names, 18))
    # A missing named participant is an error, not an empty line.
    with pytest.raises(KeyError):
        final_eval.format_rows(rows, names, 7)


# --- the addition: the exported weights, no training ------------------------------------------

def header():
    import export_model
    return export_model.read_header()


def reference_scores():
    sys.path.insert(0, os.path.dirname(__file__))
    import check_model_parity
    return check_model_parity.reference_scores


def feature_rows(seed=7, n=300):
    """Rows in the range of real features: amplitudes up to some thousands of counts, rates of
    zero crossings below 1; plus an all-zero row and a very large one."""
    rng = np.random.default_rng(seed)
    x = rng.uniform(0.0, 1.0, size=(n, 40)) * rng.choice([1.0, 50.0, 4000.0], size=(n, 1))
    x[0] = 0.0
    x[1] = 3.0e6
    return x


def test_exported_scores_are_the_parity_reference_bit_for_bit():
    model, ref = header(), reference_scores()
    for x in (feature_rows(), feature_rows(8).astype(np.float32)):
        pred, conf = final_eval.exported_scores(model, x)
        assert pred.shape == conf.shape == (len(x),) and conf.dtype == np.float32
        for i in range(len(x)):
            p = ref(model, x[i].astype(np.float64))
            assert pred[i] == int(np.argmax(p))
            assert conf[i].tobytes() == p.max().tobytes(), i
        assert len(set(pred.tolist())) > 1        # not one class for everything
    # The order of the rows does not matter to a row.
    x = feature_rows()
    back = final_eval.exported_scores(model, x[::-1])
    fwd = final_eval.exported_scores(model, x)
    assert np.array_equal(back[0][::-1], fwd[0]) and back[1][::-1].tobytes() == fwd[1].tobytes()
    # float64 weights would give float64 scores: refused, not passed on.
    wide = dict(model, kW3=model["kW3"].astype(np.float64))
    with pytest.raises(ValueError, match="float32"):
        final_eval.exported_scores(wide, x[:2])


def exported_data(sessions=(2, 3), participant=18):
    """Recordings whose gestures are the header's six classes plus one more (ignored)."""
    out = {}
    for s in sessions:
        rng = np.random.default_rng(50 + s)
        g = np.repeat(np.array([17, 15, 16, 4, 9, 11, 1], dtype=np.int16), 30)
        x = rng.uniform(0.0, 1.0, size=(len(g), 40)) * (40.0 * (1 + g[:, None] % 5))
        out[(s, participant)] = (x.astype(np.float32), g,
                                 np.arange(len(g), dtype=np.int16) % 7 + 1)
    return out


def test_exported_row_guards_first_and_never_trains(monkeypatch):
    def no_training(*a, **k):
        raise AssertionError("train_mlp called")
    monkeypatch.setattr(train, "train_mlp", no_training)
    monkeypatch.setattr(train, "predict", no_training)      # torch path
    model = header()
    gestures = list(train.GESTURES.values())
    data = exported_data()

    # Session 3 only with the word; the guard comes before the data is touched.
    for confirm in (None, "", "yes"):
        with pytest.raises(ValueError, match="refused"):
            final_eval.exported_row(model, data, gestures, 3, 18, confirm)
    with pytest.raises(ValueError, match="refused"):
        final_eval.exported_row(model, None, gestures, 3, 18, None)
    with pytest.raises(ValueError, match="refused"):
        final_eval.exported_row(model, None, gestures, 4, 18, CONFIRM)

    for session, confirm in ((2, None), (3, CONFIRM)):
        row = final_eval.exported_row(model, data, gestures, session, 18, confirm)
        x, y = dataset.subset(data, (session, 18), gestures)
        pred, conf = final_eval.exported_scores(model, x)
        want = train.summarise(y, pred, conf, np.full(len(y), 18), 6)
        for k, v in want.items():
            assert row[k] == v, k
        assert row["n_windows"] == 180 and list(row["participant_accuracy_each"]) == [18]
        assert row["eval_session"] == session and row["participant"] == 18
        assert row["trained"] is False
        assert np.sum(row["confusion"]) == 180
        json.dumps(row)

    # Other classes or another class order than the header's: refused.
    for bad in (gestures[:5], gestures[::-1], GESTURES):
        with pytest.raises(ValueError, match="header's classes"):
            final_eval.exported_row(model, data, bad, 2, 18)
    # A missing recording is an error.
    with pytest.raises(KeyError):
        final_eval.exported_row(model, data, gestures, 2, 5)


def test_exported_row_uses_the_committed_header_classes():
    model = header()
    assert model["kParticipant"] == 18 and model["kTrainSession"] == 1
    assert model["kClassGrabmyo"] == list(train.GESTURES.values())
    assert model["kClassNames"] == list(train.GESTURES)


def linenos(node, names):
    return sorted(n.lineno for n in ast.walk(node) if isinstance(n, ast.Call)
                  and ast.unparse(n.func) in names)


def test_modal_file_guards_the_exported_reader():
    tree = modal_tree()
    fn = functions(tree)
    job = fn["exported_job"]
    guard = linenos(job, {"dataset.require_evaluation_session"})
    refusal = linenos(job, {"_refuse_second_exported_run"})
    loads = linenos(job, {"np.load"})
    opens = linenos(job, {"open"})
    assert len(guard) == 1 and len(refusal) == 1
    # One evaluation file, opened after the guard and after the refusal of a second run; the
    # only other file is the report, written after it.
    assert len(loads) == 1 and len(opens) == 1
    assert guard[0] < refusal[0] < loads[0] < opens[0]
    load = next(n for n in ast.walk(job) if isinstance(n, ast.Call)
                and ast.unparse(n.func) == "np.load")
    assert ast.unparse(load.args[0]) == "_exported_features_path(session)"
    assert "read_emg" not in calls(job) and "open" in calls(job)
    # The header's person, training session and weight hash are checked before the file is read.
    checks = [n.lineno for n in ast.walk(job) if isinstance(n, ast.If)
              and ("NAMED_PARTICIPANT" in ast.unparse(n.test)
                   or "kWeightsSha256" in ast.unparse(n.test))]
    assert len(checks) == 2 and max(checks) < loads[0]
    assert "EXPORTED_TRAIN_SESSION" in ast.unparse(job)
    # It scores through final_eval and trains nothing; torch is not imported.
    assert "final_eval.exported_row" in calls(job)
    text = ast.unparse(job)
    imported = {a.name for n in ast.walk(job) if isinstance(n, ast.Import) for a in n.names}
    assert imported == {"numpy", "export_model", "final_eval", "train"}
    assert "train_mlp" not in text and "train.predict" not in text and "evaluate(" not in text
    # Its own report and refusal, not those of the first evaluation.
    assert "_report_path" not in calls(job) and "_refuse_second_run" not in calls(job)
    assert "_exported_report_path" in calls(job)
    refuse = ast.unparse(fn["_refuse_second_exported_run"])
    assert "_is_final(session)" in refuse and "_exported_report_path(session)" in refuse
    paths = ast.unparse(fn["_exported_report_path"])
    assert "final_evaluation_exported.json" in paths and "final_eval_exported_dry_run.json" in paths
    assert "'final_evaluation.json'" not in paths
    # One participant's file, by name; the final session's from the folder extract_eval wrote.
    feats = ast.unparse(fn["_exported_features_path"])
    assert "NAMED_PARTICIPANT" in feats and "_folder(session)" in feats

    # The local side: guard before the remote call, the word demanded, no session 3 in the
    # dry run.
    run = fn["_run_exported"]
    assert linenos(run, {"dataset.require_evaluation_session"})[0] < \
        linenos(run, {"exported_job.remote"})[0]
    assert "dataset.FINAL_CONFIRM" in ast.unparse(fn["exported_final"].body[1].test)
    assert "FINAL" not in ast.unparse(fn["exported_dry_run"])
    assert "_run_exported(DRY_RUN_SESSION, ''" in ast.unparse(fn["exported_dry_run"])
    # Nothing else calls the exported job or names its report.
    for name, node in fn.items():
        if name not in ("_run_exported",):
            assert "exported_job.remote" not in calls(node), name
    # The first evaluation's functions are as they were: their own refusal, their own report.
    assert "_exported" not in ast.unparse(fn["_refuse_second_run"])
    assert "_exported" not in ast.unparse(fn["_report_path"])
    assert "exported" not in ast.unparse(fn["final"]) and "exported" not in ast.unparse(fn["_run"])


def test_header_survives_the_trip_to_the_container():
    """_pack_header and _unpack_header, taken out of the Modal file (Modal is not imported)."""
    tree = modal_tree()
    keep = [n for n in tree.body
            if (isinstance(n, ast.FunctionDef) and n.name in ("_pack_header", "_unpack_header"))
            or (isinstance(n, ast.Assign) and ast.unparse(n.targets[0]) == "EXPORTED_ARRAYS")]
    assert len(keep) == 3
    space = {}
    exec(compile(ast.Module(body=keep, type_ignores=[]), "modal_final_eval.py", "exec"), space)
    import export_model
    model = header()
    packed = space["_pack_header"](model)
    assert all(type(packed[k]["data"]) is bytes for k in space["EXPORTED_ARRAYS"])
    got = space["_unpack_header"](packed)
    for k in space["EXPORTED_ARRAYS"]:
        assert got[k].dtype == model[k].dtype and got[k].shape == model[k].shape
        assert got[k].tobytes() == model[k].tobytes(), k
    assert export_model.weights_sha256(got) == model["kWeightsSha256"] == got["kWeightsSha256"]
    x = feature_rows()[:20]
    a, b = final_eval.exported_scores(model, x), final_eval.exported_scores(got, x)
    assert np.array_equal(a[0], b[0]) and a[1].tobytes() == b[1].tobytes()
