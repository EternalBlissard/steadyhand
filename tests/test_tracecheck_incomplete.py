"""A step log that ends in INCOMPLETE is rejected by both log checkers.

Uses the first trace of build/trace.txt (written by `make trace`): accepted as it is,
rejected once the marker line is appended.
"""
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
TRACES = ROOT / "build" / "trace.txt"


@pytest.fixture(scope="module")
def first_trace():
    if not TRACES.exists():
        pytest.skip("build/trace.txt is absent: run `make trace` first")
    lines = []
    with TRACES.open() as fh:
        for line in fh:
            if line == "R\n" and lines:
                break
            lines.append(line)
    assert lines[0] == "R\n" and len(lines) > 1
    return "".join(lines)


def tracecheck(text):
    return subprocess.run(["lake", "exe", "tracecheck"], cwd=ROOT / "lean", input=text,
                          capture_output=True, text=True)


def boundary(tmp_path, text):
    path = tmp_path / "run.trace"
    path.write_text(text)
    return subprocess.run([sys.executable, str(ROOT / "tests" / "check_boundary.py"), str(path)],
                          capture_output=True, text=True)


def test_tracecheck_accepts_the_complete_trace(first_trace):
    r = tracecheck(first_trace)
    assert r.returncode == 0, r.stderr
    assert "agree with the Lean model" in r.stdout


def test_tracecheck_rejects_the_marker(first_trace):
    r = tracecheck(first_trace + "INCOMPLETE\n")
    assert r.returncode == 1
    assert "INCOMPLETE" in r.stderr
    assert "agree" not in r.stdout


def test_boundary_accepts_the_complete_trace(tmp_path, first_trace):
    r = boundary(tmp_path, first_trace)
    assert r.returncode == 0, r.stderr


def test_boundary_rejects_the_marker(tmp_path, first_trace):
    r = boundary(tmp_path, first_trace + "INCOMPLETE\n")
    assert r.returncode == 1
    lines = first_trace.count("\n") + 1
    assert r.stderr.strip() == f"line {lines}: log is INCOMPLETE"
    assert "violation" not in r.stdout + r.stderr
