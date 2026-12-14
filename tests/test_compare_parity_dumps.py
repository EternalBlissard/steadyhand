"""compare_parity_dumps.py on dumps of the host binary: a second dump may differ from the first
in scores within the limit and in nothing else. Without QNX.

`make model-parity` builds the binary; `make test-host` does that before pytest.
"""
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "tests" / "compare_parity_dumps.py"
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


def compare(tmp_path, host, guest, *extra):
    h, g = tmp_path / "host.dump", tmp_path / "guest.dump"
    h.write_text("".join(line + "\n" for line in host))
    g.write_text("".join(line + "\n" for line in guest))
    return subprocess.run([sys.executable, str(SCRIPT), *extra, str(h), str(g)], capture_output=True, text=True)


def changed(lines, field, change):
    """A copy with one field of window line LINE replaced by change(old text), and the
    1-based number of that line in the dump."""
    out = list(lines)
    at = window_line(out, LINE)
    t = out[at].split()
    t[field] = change(t[field])
    out[at] = " ".join(t)
    return out, at + 1


def last_digit(v):
    """The same text with its last digit changed."""
    return v[:-1] + ("1" if v[-1] != "1" else "2")


def test_identical_dumps_pass(tmp_path, lines):
    assert len([x for x in lines if x.startswith("window ")]) == WINDOWS
    r = compare(tmp_path, lines, lines, "--name", "guest replay")
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout == "guest replay: identical to the host dump\n"


def test_a_score_moved_by_1e_7_passes_and_is_stated(tmp_path, lines):
    out, _ = changed(lines, 45, lambda v: f"{float(v) + 1e-7:.9g}")
    r = compare(tmp_path, lines, out, "--name", "guest replay")
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout == (f"guest replay: against the host dump, 1 of {WINDOWS} lines differ, in score columns "
                        "only; largest host-to-guest score difference 1.0e-07 (limit 1e-05)\n")
    # qnx/check.sh collects this exact text for the Python figure of the short report.
    assert "largest score difference" not in r.stdout


def test_a_score_moved_by_2e_5_fails(tmp_path, lines):
    out, number = changed(lines, 47, lambda v: f"{float(v) + 2e-5:.9g}")
    r = compare(tmp_path, lines, out, "--name", "guest replay")
    assert r.returncode == 1
    assert r.stdout == (f"FAIL guest replay: against the host dump, line {number}: "
                        "score difference 2.0e-05 above 1e-05\n")


def test_the_limit_is_the_python_one_and_equal_passes(monkeypatch):
    sys.path.insert(0, str(ROOT / "tests"))
    import check_model_parity
    import compare_parity_dumps as c
    assert c.SCORE_LIMIT is check_model_parity.SCORE_LIMIT
    line = "window 0 0 1 2 " + " ".join(["0.5"] * 40) + " 0 0 0 0 0 {} 3"
    monkeypatch.setattr(c, "SCORE_LIMIT", 0.25)         # exact in binary: no rounding at the edge
    assert c.compare(line.format("0.5"), line.format("0.75")) == (1, 1, 0.25)
    with pytest.raises(c.Differs, match="score difference"):
        c.compare(line.format("0.5"), line.format("0.7500001"))


def test_a_score_that_is_not_a_number_fails(tmp_path, lines):
    for text in ("nan", "inf", "x"):
        out, number = changed(lines, 50, lambda v: text)
        r = compare(tmp_path, lines, out)
        assert r.returncode == 1 and f"line {number}: score 5 is not a comparable number" in r.stdout


@pytest.mark.parametrize("field, name, change", [
    (5, "feature 0", last_digit),                           # RMS of channel 0, last printed digit
    (44, "feature 39", last_digit),
    (1, "segment", lambda v: str(int(v) + 1)),
    (2, "start", lambda v: str(int(v) + 1)),
    (3, "end", lambda v: str(int(v) + 1)),
    (4, "CRC-32", lambda v: str(int(v) ^ 1)),
    (51, "class", lambda v: str((int(v) + 1) % 6)),
])
def test_a_changed_field_that_is_not_a_score_fails_and_is_named(tmp_path, lines, field, name, change):
    out, number = changed(lines, field, change)
    r = compare(tmp_path, lines, out, "--name", "guest replay")
    assert r.returncode == 1
    assert r.stdout.startswith(f"FAIL guest replay: against the host dump, line {number}: {name} differs (")
    assert len(r.stdout.splitlines()) == 1
    # The same in the other direction: neither dump is the reference.
    assert compare(tmp_path, out, lines).returncode == 1


def test_a_feature_equal_as_a_number_but_not_as_text_fails(tmp_path, lines):
    out, number = changed(lines, 5, lambda v: v + "0" if "." in v and "e" not in v else v + ".0")
    r = compare(tmp_path, lines, out)
    assert r.returncode == 1 and f"line {number}: feature 0 differs" in r.stdout


def test_a_missing_line_fails(tmp_path, lines):
    out = list(lines)
    del out[window_line(out, LINE)]
    r = compare(tmp_path, lines, out)
    assert r.returncode == 1 and r.stdout.startswith("FAIL guest: against the host dump, ")
    # A missing last line leaves nothing else to differ.
    r = compare(tmp_path, lines, lines[:-1])
    assert r.returncode == 1
    assert f"number of lines differs ({len(lines)} / {len(lines) - 1})" in r.stdout
    assert compare(tmp_path, lines[:-1], lines).returncode == 1


def test_a_truncated_line_fails(tmp_path, lines):
    out = list(lines)
    at = window_line(out, LINE)
    out[at] = " ".join(out[at].split()[:-1])
    r = compare(tmp_path, lines, out)
    assert r.returncode == 1
    assert f"line {at + 1}: number of fields differs (52 / 51, 52 expected)" in r.stdout


def test_a_changed_header_line_fails(tmp_path, lines):
    assert not lines[0].startswith("window ") and not lines[1].startswith("window ")
    for at in (0, 1):
        out = list(lines)
        out[at] = out[at] + "1"
        r = compare(tmp_path, lines, out)
        assert r.returncode == 1 and f"line {at + 1}: header line differs" in r.stdout


def test_an_empty_dump_or_a_missing_file_exits_2(tmp_path, lines):
    assert compare(tmp_path, [], []).returncode == 2
    assert compare(tmp_path, [], lines).returncode == 2
    r = compare(tmp_path, lines, [], "--name", "guest replay")
    assert r.returncode == 2 and r.stdout == "" and "guest replay: no window line in the guest dump" in r.stderr
    h = tmp_path / "host.dump"
    r = subprocess.run([sys.executable, str(SCRIPT), str(h), str(tmp_path / "nothing.dump")], capture_output=True)
    assert r.returncode == 2
    assert subprocess.run([sys.executable, str(SCRIPT)], capture_output=True).returncode == 2
