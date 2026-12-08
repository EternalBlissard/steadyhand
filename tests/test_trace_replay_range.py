"""The trace replay refuses a number that a 32-bit field cannot hold.

`tests/trace_replay.cpp` casts every number of a trace line to `std::uint32_t`. Before the
range check a model value of 2^32 or more was cut down silently: 2^32 + 5 was replayed as 5.
Needs build/trace_replay (written by `make trace`).
"""
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
REPLAY = ROOT / "build" / "trace_replay"

# First valid command of a run: seq 5, gesture 2, confidence 32767. State and output after it.
STATE = "3 1 0 1 -1 0 0 {last} 0 0 0 0 0 0 0 1"
OUTPUT = "0 0 0 0 0 0 1 3"


def line(seq, last=None, state=STATE, output=OUTPUT):
    return f"1 {seq} 2 32767 {state.format(last=seq if last is None else last)} {output}\n"


def replay(text):
    if not REPLAY.exists():
        pytest.skip("build/trace_replay is absent: run `make trace` first")
    return subprocess.run([str(REPLAY)], input=text, capture_output=True, text=True)


def test_good_line_is_replayed():
    # One step cannot cover every event, so the run still ends 1, but only for coverage.
    r = replay("R\n" + line(5))
    assert "MISMATCH" not in r.stderr and "out of range" not in r.stderr
    assert "1 steps in 1 traces, 0 mismatches" in r.stdout
    assert r.returncode == 1 and "coverage incomplete" in r.stderr


def test_largest_number_is_accepted():
    r = replay("R\n" + line(4294967295))
    assert "MISMATCH" not in r.stderr and "out of range" not in r.stderr
    assert "1 steps in 1 traces, 0 mismatches" in r.stdout


def test_seq_of_two_to_the_32_is_refused_with_the_line_number():
    r = replay("R\n" + line(5) + line(4294967296))
    assert r.returncode == 1
    assert "line 3: number 2 (4294967296) is out of range" in r.stderr
    assert "0 mismatches" not in r.stdout


def test_number_that_would_wrap_onto_the_right_value_is_refused():
    # 2^32 + 5 narrows to 5: without the check this line agrees with the C++ step.
    r = replay("R\n" + line(4294967301, last=5))
    assert r.returncode == 1
    assert "line 2: number 2 (4294967301) is out of range" in r.stderr
    assert "0 mismatches" not in r.stdout


@pytest.mark.parametrize("text, field", [
    (line(5, state=STATE.replace("3 1 0 1 -1", "3 1 -1 1 -1")), 7),   # -1 where there is no "none"
    (line(5, state=STATE.replace("3 1 0 1 -1", "3 1 0 1 -2")), 9),    # below -1
    (line(5, last=4294967296), 12),                                   # state field above 2^32 - 1
    (line(5, state=STATE.replace("3 1 0", "259 1 0", 1)), 5),         # mode 259 narrows to 3
])
def test_other_unrepresentable_numbers_are_refused(text, field):
    r = replay("R\n" + text)
    assert r.returncode == 1
    assert f"line 2: number {field} (" in r.stderr and "out of range" in r.stderr
