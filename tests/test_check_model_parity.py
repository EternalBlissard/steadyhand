"""check_model_parity.py on dumps of the host binary: it accepts a true dump and notices a
changed score, count feature, window bound or a missing line. Without QNX.

`make model-parity` builds the binary; `make test-host` does that before pytest.
"""
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "tests" / "check_model_parity.py"
BINARY = ROOT / "build" / "model_parity_test"
REPLAY = ROOT / "data" / "sample" / "replay_p18.emg"
SEGMENT = 10240
WINDOWS = 388
LINE = 200          # the `window` line that is changed: segment 2, not first or last


@pytest.fixture(scope="module")
def lines():
    if not BINARY.exists():
        pytest.fail(f"{BINARY} is missing: run `make model-parity` first")
    r = subprocess.run([str(BINARY), "--dump", str(REPLAY), str(SEGMENT)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    return r.stdout.splitlines()


def window_line(lines, n):
    """Index in `lines` of the n-th `window` line."""
    return [i for i, line in enumerate(lines) if line.startswith("window ")][n]


def check(tmp_path, lines, *extra, emg=REPLAY, segment=SEGMENT):
    path = tmp_path / "dump.txt"
    path.write_text("\n".join(lines) + "\n")
    return subprocess.run([sys.executable, str(SCRIPT), "--emg", str(emg), "--segment", str(segment),
                           *extra, str(path)], capture_output=True, text=True)


def changed(lines, field, change):
    """A copy with one field of window line LINE replaced by change(old text)."""
    out = list(lines)
    at = window_line(out, LINE)
    t = out[at].split()
    where = f"({t[1]}, {t[2]}, {t[3]})"
    t[field] = change(t[field])
    out[at] = " ".join(t)
    return out, where


def test_accepts_the_host_dump(tmp_path, lines):
    r = check(tmp_path, lines, "--expect-windows", str(WINDOWS))
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout.startswith(f"replay_p18: {WINDOWS} windows, same samples, features and class")
    assert "(limit 1e-05)" in r.stdout
    assert len(r.stdout.splitlines()) == 1


def test_name_option_labels_the_line(tmp_path, lines):
    r = check(tmp_path, lines, "--name", "guest replay")
    assert r.returncode == 0 and r.stdout.startswith("guest replay: ")


def test_rejects_a_score_moved_by_1e_4(tmp_path, lines):
    # Field 45 is the first score. 1e-4 is ten times the limit and too small to move the class
    # on most windows; either way the window is named.
    out, where = changed(lines, 45, lambda v: f"{float(v) + 1e-4:.9g}")
    r = check(tmp_path, out)
    assert r.returncode == 1
    assert r.stdout.startswith("FAIL replay_p18: ") and where in r.stdout
    assert "score difference" in r.stdout


def test_rejects_a_count_feature_moved_by_one_count(tmp_path, lines):
    # Field 5 + 2 is the zero-crossing feature of channel 0: count / window length.
    at = window_line(lines, LINE)
    t = lines[at].split()
    n = int(t[3]) - int(t[2])
    out, where = changed(lines, 7, lambda v: f"{(round(float(v) * n) + 1) / n:.17g}")
    r = check(tmp_path, out)
    assert r.returncode == 1
    assert where in r.stdout and "count features differ" in r.stdout


def test_rejects_an_amplitude_feature_outside_the_tolerance(tmp_path, lines):
    out, where = changed(lines, 5, lambda v: f"{float(v) * (1 + 1e-7):.17g}")
    r = check(tmp_path, out)
    assert r.returncode == 1
    assert where in r.stdout and "amplitude features differ" in r.stdout


def test_rejects_a_window_end_moved_by_one(tmp_path, lines):
    out, _ = changed(lines, 3, lambda v: str(int(v) + 1))
    r = check(tmp_path, out)
    assert r.returncode == 1
    assert f"window {LINE}: bounds" in r.stdout


def test_rejects_a_changed_crc(tmp_path, lines):
    out, where = changed(lines, 4, lambda v: str(int(v) ^ 1))
    r = check(tmp_path, out)
    assert r.returncode == 1
    assert where in r.stdout and "CRC-32" in r.stdout


def test_rejects_a_changed_class(tmp_path, lines):
    out, where = changed(lines, 51, lambda v: str((int(v) + 1) % 6))
    r = check(tmp_path, out)
    assert r.returncode == 1
    assert where in r.stdout and "class" in r.stdout


def test_rejects_a_missing_line(tmp_path, lines):
    out = list(lines)
    del out[window_line(out, LINE)]
    r = check(tmp_path, out, "--expect-windows", str(WINDOWS))
    assert r.returncode == 1
    assert f"{WINDOWS - 1} windows in the dump, {WINDOWS} expected" in r.stdout
    # Without the count the bounds still give it away.
    r = check(tmp_path, out)
    assert r.returncode == 1 and f"window {LINE}: bounds" in r.stdout


def test_rejects_a_truncated_line(tmp_path, lines):
    out = list(lines)
    at = window_line(out, LINE)
    out[at] = " ".join(out[at].split()[:-1])
    r = check(tmp_path, out)
    assert r.returncode == 1 and "fields, 52 expected" in r.stdout


def test_rejects_an_empty_dump(tmp_path):
    r = check(tmp_path, [])
    assert r.returncode == 1 and "0 windows in the dump" in r.stdout


def test_unusable_arguments_exit_2(tmp_path, lines):
    assert check(tmp_path, lines, segment=10000).returncode == 2          # does not divide the file
    assert check(tmp_path, lines, emg=tmp_path / "nothing.emg").returncode == 2
    assert subprocess.run([sys.executable, str(SCRIPT)], capture_output=True).returncode == 2


@pytest.mark.parametrize("case", ["working", "full-scale"])
def test_noise_files_agree_on_the_host(tmp_path, case):
    path = tmp_path / "noise.emg"
    r = subprocess.run([sys.executable, str(SCRIPT), "--write-noise", str(path), "--noise", case],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    d = subprocess.run([str(BINARY), "--dump", str(path), "2048"], capture_output=True, text=True)
    assert d.returncode == 0, d.stderr
    r = check(tmp_path, d.stdout.splitlines(), "--expect-windows", "34", emg=path, segment=2048)
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout.startswith("noise: 34 windows")


def test_write_noise_needs_a_case(tmp_path):
    r = subprocess.run([sys.executable, str(SCRIPT), "--write-noise", str(tmp_path / "n.emg")], capture_output=True)
    assert r.returncode == 2 and not (tmp_path / "n.emg").exists()
