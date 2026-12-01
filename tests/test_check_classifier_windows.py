"""check_classifier_windows.py on generated `.windows` files over the curated replay: every
rule, without QNX. The classes in the good files are Python's own, so what is tested is that
the checker finds the windows, the samples and a class that differs."""
import os
import subprocess
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import check_classifier_windows as checker  # noqa: E402
import check_model_parity  # noqa: E402

import export_model  # noqa: E402
import features  # noqa: E402
from emg_format import read_emg  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "tests" / "check_classifier_windows.py"
EMG = ROOT / "data" / "sample" / "replay_p18.emg"
SIDECAR = ROOT / "data" / "sample" / "replay_p18.json"
RATE = 2048
LENGTH = 40960
SEGMENT = 10240

_, SAMPLES = read_emg(EMG)
MODEL = export_model.read_header(check_model_parity.HEADER)


def b(k):
    return (k * RATE * 50) // 1000


def python_class(source, n):
    ref = check_model_parity.reference_scores(MODEL, features.window_features(SAMPLES[source:source + n]))
    return int(np.argmax(ref)), int(float(ref.max()) * 32767)


def rows(n_hops, rewind_hop=None):
    """What the classifier writes for a stream opened at sample 0: a `G` at every join, wrap
    and at `rewind_hop` (the hop that starts at source 0 again), a `W` for every four hops
    that follow each other in one trial."""
    out = [["O", 0, 111]]
    source, sources, seq = 0, {}, 0
    for k in range(1, n_hops + 1):
        if k == rewind_hop:
            source = 0
        if k > 1 and source % SEGMENT == 0:
            out.append(["G", k, "segment"])
            sources = {}
        sources[k] = source
        source = (source + b(k) - b(k - 1)) % LENGTH
        if k - 3 in sources:
            n = b(k) - b(k - 4)
            seq += 1
            gesture, confidence = python_class(sources[k - 3], n)
            # The last column, the gesture sent, is not this checker's: it is written as the class.
            out.append(["W", k - 3, k, b(k - 4), n, sources[k - 3], "sent", gesture, confidence, seq, 80, gesture])
    return out


def run(tmp_path, lines, *flags, raw=None, sidecar=SIDECAR):
    path = tmp_path / "x.producer.1.windows"
    path.write_text("".join(" ".join(str(x) for x in r) + "\n" for r in lines) if raw is None else raw)
    r = subprocess.run([sys.executable, str(SCRIPT), "--emg", str(EMG), "--sidecar", str(sidecar), *flags, str(path)],
                       capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def windows(lines):
    return [r for r in lines if r[0] == "W"]


def test_good_file_with_wrap_and_rewind(tmp_path):
    lines = rows(460, rewind_hop=436)   # wrap at hop 401; b(435) = 44544 = 87 * 512
    n = len(windows(lines))
    code, out = run(tmp_path, lines, "--require-wrap", "--require-rewind")
    assert code == 0 and out.startswith("schedule OK"), out
    assert f"{n} windows on the training schedule" in out and f"{n} classes equal Python's (0 ties)" in out, out
    assert "54 after a wrap, 22 after a rewind" in out and "largest confidence difference 0" in out, out


def test_source_shifted_by_one_sample(tmp_path):
    lines = rows(30)
    row = next(r for r in windows(lines) if r[5] == 204 and r[4] == 410)
    row[4], row[5] = 409, 205
    code, out = run(tmp_path, lines)
    assert code == 1 and out.startswith("schedule BAD") and "source 205..614" in out, out
    assert "not a training window" in out, out


def test_window_over_a_join(tmp_path):
    lines = rows(30)
    row = windows(lines)[10]
    row[4], row[5] = 410, SEGMENT - 204
    code, out = run(tmp_path, lines)
    assert code == 1 and "crosses the join at 10240" in out, out
    row[5] = LENGTH - 204
    code, out = run(tmp_path, lines)
    assert code == 1 and "crosses the end of the file" in out, out


def test_wrong_class(tmp_path):
    lines = rows(30)
    row = windows(lines)[7]
    row[7] = (row[7] + 1) % 6
    code, out = run(tmp_path, lines)
    assert code == 1 and f"class {row[7]}" in out and "Python gives" in out, out


def test_flat_line_needs_the_schedule_but_no_class(tmp_path):
    lines = rows(30)
    row = windows(lines)[5]
    row[6:10] = ["flat", "-", "-", "-"]
    row[11] = "-"
    code, out = run(tmp_path, lines)
    assert code == 0 and f"{len(windows(lines)) - 1} classes equal" in out, out
    row[5] += 1
    code, out = run(tmp_path, lines)
    assert code == 1 and "not a training window" in out, out


def test_required_wrap_or_rewind_missing(tmp_path):
    lines = rows(420)   # the wrap, no rewind
    assert run(tmp_path, lines, "--require-wrap")[0] == 0
    code, out = run(tmp_path, lines, "--require-wrap", "--require-rewind")
    assert code == 1 and "after a rewind, one expected" in out, out
    code, out = run(tmp_path, rows(120), "--require-wrap")
    assert code == 1 and "after a wrap, one expected" in out, out


def test_rewind_off_the_512_sample_phase(tmp_path):
    lines = rows(40, rewind_hop=14)   # b(13) = 1331
    code, out = run(tmp_path, lines)
    assert code == 1 and "rewind shows at global sample 1331, not a multiple of 512" in out, out


def test_class_is_read_and_not_the_gesture_sent(tmp_path):
    lines = rows(30)
    n = len(windows(lines))
    for row in windows(lines):
        row[11] = 0   # what was sent differs from the class: no rule of this checker
    code, out = run(tmp_path, lines)
    assert code == 0 and f"{n} classes equal Python's" in out, out
    del windows(lines)[3][11]   # the ten-field line of before
    code, out = run(tmp_path, lines)
    assert code == 1 and "cannot read" in out, out


def test_cut_last_line_is_ignored(tmp_path):
    lines = rows(30)
    whole = "".join(" ".join(str(x) for x in r) + "\n" for r in lines)
    code, out = run(tmp_path, lines, raw=whole + "W 28 31 2764 409 99")
    assert code == 0 and f"{len(windows(lines))} windows" in out, out
    code, out = run(tmp_path, lines, raw=whole + "W 28 31 2764 409 99\n")
    assert code == 1 and "cannot read" in out, out


def test_unusable_arguments(tmp_path):
    code, out = run(tmp_path, rows(10), sidecar=tmp_path / "none.json")
    assert code == 2 and out.startswith("schedule BAD"), out
    r = subprocess.run([sys.executable, str(SCRIPT), str(tmp_path / "x.windows")], capture_output=True, text=True)
    assert r.returncode == 2


def test_tie_rule(tmp_path, monkeypatch):
    path = tmp_path / "x.windows"
    segments = [(i * SEGMENT, SEGMENT) for i in range(4)]

    def scores(first, second):
        return lambda model, feats: np.array([first, second, 0, 0, 0, 1 - first - second], dtype=np.float32)

    monkeypatch.setattr(check_model_parity, "reference_scores", scores(0.500004, 0.499996))
    path.write_text("O 0 1\nW 7 10 614 410 614 sent 1 16000 1 80 1\n")
    c = checker.check(str(path), SAMPLES, RATE, segments, MODEL)
    assert c["ties"] == ["line 2: 1 for 0"] and c["classes"] == 1
    monkeypatch.setattr(check_model_parity, "reference_scores", scores(0.5001, 0.4999))
    with np.testing.assert_raises(checker.Bad):
        checker.check(str(path), SAMPLES, RATE, segments, MODEL)
