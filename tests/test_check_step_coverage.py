"""The coverage check of supervisor/step.cpp passes on the full trace set and fails on a gap.

Needs build/coverage/trace_replay and build/trace.txt (written by `make coverage`).
"""
import re
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
CHECK = ROOT / "tests" / "check_step_coverage.py"
BINARY = ROOT / "build" / "coverage" / "trace_replay"
TRACE = ROOT / "build" / "trace.txt"
DIRECTED = ROOT / "build" / "trace-directed.txt"   # the directed traces only, also by `make coverage`
ALLOWED = ROOT / "tests" / "step_coverage_allowed.txt"


def check(tmp_path, trace=TRACE, allowed=ALLOWED):
    if not BINARY.exists() or not TRACE.exists():
        pytest.skip("build/coverage/trace_replay or build/trace.txt is absent: run `make coverage` first")
    return subprocess.run([sys.executable, str(CHECK), "--trace", str(trace), "--allowed",
                           str(allowed), "--out", str(tmp_path)], capture_output=True, text=True)


def traces():
    """The trace file as a list of traces, each starting with its `R` line."""
    return ["R\n" + body for body in TRACE.read_text().split("R\n")[1:]]


def test_full_trace_file_has_no_gap(tmp_path):
    r = check(tmp_path)
    assert r.returncode == 0, r.stdout + r.stderr
    last = r.stdout.splitlines()[-1]
    assert last.startswith("coverage: ") and last.endswith(" allowed, 0 gaps")
    assert "gap:" not in r.stdout and "allowed list:" not in r.stdout
    # The host line of `make check` takes the last "N steps" line of the log: none from here.
    assert " steps in " not in r.stdout


def directed_traces():
    if not DIRECTED.exists():
        pytest.skip("build/trace-directed.txt is absent: run `make coverage` first")
    return ["R\n" + body for body in DIRECTED.read_text().split("R\n")[1:]]


def test_directed_file_is_the_start_of_the_full_trace_file():
    if not TRACE.exists():
        pytest.skip("build/trace.txt is absent: run `make coverage` first")
    directed = directed_traces()
    assert len(directed) == 42
    assert traces()[:len(directed)] == directed
    assert len(traces()) == len(directed) + 40


def test_directed_traces_alone_have_no_gap(tmp_path):
    directed_traces()
    r = check(tmp_path, trace=DIRECTED)
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout.splitlines()[-1].endswith(" allowed, 0 gaps")
    assert "gap:" not in r.stdout and "allowed list:" not in r.stdout


def test_directed_traces_without_the_last_seven_leave_the_gaps_those_were_written_for(tmp_path):
    # Poses 3 and 4 as a target, a recovery from RELAX_SAFE that misses the deadline, and
    # three input-and-mode pairs: before these traces only the random ones reached them.
    cut = tmp_path / "cut.txt"
    cut.write_text("".join(directed_traces()[:-7]))
    r = check(tmp_path, trace=cut)
    assert r.returncode == 1
    gaps = [" ".join(line.split()) for line in r.stdout.splitlines() if line.startswith("gap:")]
    # Without the line numbers, which move when step.cpp is edited.
    assert [re.split(r"step\.cpp:\d+ ", gap)[1] for gap in gaps if "step.cpp:" in gap] == [
        "pose: switch (gesture) {",
        "pose: switch (gesture) {",
        "pose: case 3: return {700, 700, 100, 100, 100};",
        "pose: case 4: return {800, 100, 900, 900, 900};",
        "tickModes: if (p::deadlineTicks < s.ticksSinceValid) {",
        "tickModes: return {backToOrigin(s), Reply::None, Event::RecoveryFailed};",
    ]
    assert [gap.split("unexpected: ")[1] for gap in gaps if "step.cpp:" not in gap] == [
        "input rejected in HOLD_SAFE 0", "input rejected in RELAX_SAFE 0",
        "input replaceSession in HOLD_SAFE 0"]
    assert r.stdout.splitlines()[-1].endswith(" 9 gaps")


def test_first_trace_alone_fails_and_names_lines_of_step_cpp(tmp_path):
    if not TRACE.exists():
        pytest.skip("build/trace.txt is absent: run `make coverage` first")
    one = tmp_path / "one.txt"
    one.write_text(traces()[0])
    r = check(tmp_path, trace=one)
    assert r.returncode == 1
    assert "gap: line never ran: step.cpp:" in r.stdout
    assert "gap: branch never taken" in r.stdout
    assert not r.stdout.splitlines()[-1].endswith(" 0 gaps")


def test_trace_set_without_the_saturation_trace_fails(tmp_path):
    # Only one directed trace (the longest) runs a counter up to counterMax; without it the
    # "stay at counterMax" outcome of satSucc is never taken, and nothing else is lost.
    # gcov has no branch record for that conditional, so the replay's own count is the gap.
    if not TRACE.exists():
        pytest.skip("build/trace.txt is absent: run `make coverage` first")
    all_traces = traces()
    longest = max(range(len(all_traces)), key=lambda i: all_traces[i].count("\n"))
    cut = tmp_path / "cut.txt"
    cut.write_text("".join(t for i, t in enumerate(all_traces) if i != longest))
    r = check(tmp_path, trace=cut)
    assert r.returncode == 1
    gaps = [line for line in r.stdout.splitlines() if line.startswith("gap:")]
    assert gaps == ["gap: count of the replay is 0 or unexpected: "
                    "tick with the command age at counterMax 0"]
    assert r.stdout.splitlines()[-1].endswith(" 1 gaps")


def test_allowed_entry_that_matches_nothing_fails(tmp_path):
    extra = tmp_path / "allowed.txt"
    extra.write_text(ALLOWED.read_text() +
                     "line | stepForce | return s; | a line the traces do run\n")
    r = check(tmp_path, allowed=extra)
    assert r.returncode == 1
    assert "allowed entry matches nothing: line | stepForce | return s;" in r.stdout
    assert r.stdout.splitlines()[-1].endswith(" 0 gaps, 1 problems in the allowed list")


def test_entry_cannot_cover_two_gaps_of_the_same_text(tmp_path):
    # With one trace only, `return {s};` in tickModes is unrun at more than one line. The
    # entry for the line after the switch must not hide the others.
    if not TRACE.exists():
        pytest.skip("build/trace.txt is absent: run `make coverage` first")
    one = tmp_path / "one.txt"
    one.write_text("R\n" + traces()[0].split("\n", 2)[1] + "\n")
    r = check(tmp_path, trace=one)
    assert r.returncode == 1
    assert "it must name exactly one: line | tickModes | return {s};" in r.stdout
    assert r.stdout.count("tickModes: return {s};") >= 2


def test_entry_for_a_condition_in_the_source_is_refused(tmp_path):
    bad = tmp_path / "allowed.txt"
    bad.write_text(ALLOWED.read_text() +
                   "line | satSucc | std::uint32_t satSucc(std::uint32_t n) { return n; } | not a return after a switch\n"
                   "branch | satSucc | x | no such kind\n")
    r = check(tmp_path, allowed=bad)
    assert r.returncode == 1
    assert "a `line` entry is allowed for a `return` only" in r.stdout
    assert "kind `branch` is not one of" in r.stdout
