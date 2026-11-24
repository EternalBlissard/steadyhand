"""check_senders.py on small hand-written files: the comparison rule, without QNX."""
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent / "check_senders.py"
ACCEPTED = 1


def trace_line(kind, a=0, reply=0):
    f = [0] * 28
    f[0], f[1], f[26] = kind, a, reply
    return " ".join(map(str, f))


class Log:
    """Builds <name>.trace and <name>.times line by line."""

    def __init__(self):
        self.trace, self.times, self.us = [], [], 0

    def start(self, sample, value=0):
        self.trace.append("R")
        self.times.append("R")
        return self.force(sample, value)

    def _add(self, line, sample=-1):
        self.us += 1000
        self.trace.append(line)
        self.times.append(f"{self.us} {sample}")
        return self

    def tick(self):
        return self._add(trace_line(0))

    def command(self, seq, reply=ACCEPTED):
        return self._add(trace_line(1, seq, reply))

    def force(self, sample, value=0):
        return self._add(trace_line(3, value), sample)

    def write(self, directory, name="s"):
        (directory / f"{name}.trace").write_text("".join(x + "\n" for x in self.trace))
        (directory / f"{name}.times").write_text("".join(x + "\n" for x in self.times))


def report(directory, role, n, lines, name="s"):
    (directory / f"{name}.{role}.{n}.sent").write_text("".join(x + "\n" for x in lines))


def answered(seq, outcome, run, value=None):
    tail = "" if value is None else f" {value}"
    return [f"S {seq}", f"A {seq} {outcome} {run}{tail}"]


def run(directory, name="s"):
    r = subprocess.run([sys.executable, str(SCRIPT), str(directory), name], capture_output=True, text=True)
    return r.returncode, r.stdout


def agreeing(directory):
    """One run: force samples 1 (waiting), 2..5; commands 1 (no run), 2..4."""
    log = Log().start(2).command(2).tick().force(3).command(3).force(4, 400).command(4, 2).force(5)
    log.write(directory)
    report(directory, "producer", 1,
           answered(1, "norun", 0) + answered(2, "run", 1, 1) + answered(3, "run", 1, 1) + answered(4, "run", 1, 2))
    report(directory, "force", 1,
           answered(1, "waiting", 0, 0) + answered(2, "run", 1, 0) + answered(3, "run", 1, 0) +
           answered(4, "run", 1, 400) + answered(5, "run", 1, 0))
    return log


def drop(log, index):
    del log.trace[index]
    del log.times[index]
    return log


def test_agreeing_set(tmp_path):
    agreeing(tmp_path)
    code, out = run(tmp_path)
    assert code == 0
    assert "senders agree" in out
    assert "producer x1 sent 4, in-run 3, refused 0, no-run 1" in out
    assert "force x1 sent 5, in-run 4, refused 0, waiting 1" in out
    assert "log run 1: 3 commands, 4 force" in out


def test_command_line_removed(tmp_path):
    log = agreeing(tmp_path)
    drop(log, log.trace.index(trace_line(1, 3, ACCEPTED))).write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "command missing from the log: seq 3, run 1" in out
    assert "1 mismatch(es)" in out


def test_command_line_removed_from_the_trace_only(tmp_path):
    log = agreeing(tmp_path)
    del log.trace[log.trace.index(trace_line(1, 3, ACCEPTED))]
    log.write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "command missing from the log: seq 3, run 1" in out
    assert "force samples not compared" in out
    assert "2 mismatch(es)" in out


def test_force_line_removed(tmp_path):
    log = agreeing(tmp_path)
    drop(log, log.times.index("6000 4")).write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "force sample missing from the log: seq 4, run 1, value 400" in out


def test_seq_changed(tmp_path):
    log = agreeing(tmp_path)
    at = log.trace.index(trace_line(1, 3, ACCEPTED))
    log.trace[at] = trace_line(1, 30, ACCEPTED)
    log.write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "command missing from the log: seq 3" in out
    assert "command in the log that no fixture reports: seq 30" in out


def test_force_value_changed(tmp_path):
    log = agreeing(tmp_path)
    at = log.times.index("6000 4")
    log.trace[at] = trace_line(3, 399)
    log.write(tmp_path)
    assert run(tmp_path)[0] == 1


def test_extra_log_line(tmp_path):
    agreeing(tmp_path).command(5).write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "command in the log that no fixture reports: seq 5, run 1" in out


def test_order_changed(tmp_path):
    log = agreeing(tmp_path)
    a, b = log.trace.index(trace_line(1, 2, ACCEPTED)), log.trace.index(trace_line(1, 3, ACCEPTED))
    log.trace[a], log.trace[b] = log.trace[b], log.trace[a]
    log.write(tmp_path)
    assert run(tmp_path)[0] == 1


def test_unanswered_send_not_in_log(tmp_path):
    agreeing(tmp_path)
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("S 5\n")
    code, out = run(tmp_path)
    assert code == 0
    assert "unanswered sends 1 (0 in the log)" in out


def test_unanswered_send_in_log(tmp_path):
    agreeing(tmp_path).command(5).write(tmp_path)
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("S 5\n")
    code, out = run(tmp_path)
    assert code == 0
    assert "unanswered sends 1 (1 in the log)" in out


def test_unanswered_send_must_be_the_next_one(tmp_path):
    agreeing(tmp_path).command(6).write(tmp_path)
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("S 5\n")
    assert run(tmp_path)[0] == 1


def test_two_unanswered_sends_in_one_report(tmp_path):
    agreeing(tmp_path)
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("S 5\nS 6\n")
    code, out = run(tmp_path)
    assert code == 1
    assert "more than one send without an answer" in out


def test_line_cut_short_by_the_kill(tmp_path):
    agreeing(tmp_path)
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("S 5\nA 5 ru")
    code, out = run(tmp_path)
    assert code == 0
    assert "unanswered sends 1" in out


def two_producers(directory):
    """Session replaced: the first producer is killed mid-send, both start at seq 1."""
    log = Log().start(1).command(1).command(2).command(1).command(2)
    log.write(directory)
    report(directory, "force", 1, answered(1, "run", 1, 0))
    report(directory, "producer", 1, answered(1, "run", 1, 1) + ["S 2"])
    report(directory, "producer", 2, answered(1, "run", 1, 1) + answered(2, "run", 1, 1))
    return log


def test_two_producers(tmp_path):
    two_producers(tmp_path)
    code, out = run(tmp_path)
    assert code == 0
    assert "producer x2 sent 4, in-run 3" in out
    assert "unanswered sends 1 (1 in the log)" in out


def test_two_producers_unanswered_send_absent(tmp_path):
    log = two_producers(tmp_path)
    drop(log, 3).write(tmp_path)
    code, out = run(tmp_path)
    assert code == 0
    assert "unanswered sends 1 (0 in the log)" in out


def test_two_producers_line_removed(tmp_path):
    log = two_producers(tmp_path)
    drop(drop(log, 3), 3).write(tmp_path)
    assert run(tmp_path)[0] == 1


def test_refused_producer_leaves_no_line(tmp_path):
    agreeing(tmp_path)
    report(tmp_path, "producer", 2, answered(1, "refused", 0) + answered(2, "refused", 0))
    code, out = run(tmp_path)
    assert code == 0
    assert "producer x2 sent 6, in-run 3, refused 2" in out


def test_two_runs(tmp_path):
    log = Log().start(2).command(1).start(9).command(7)
    log.write(tmp_path)
    report(tmp_path, "force", 1, answered(2, "run", 1, 0) + answered(8, "waiting", 1, 0) + answered(9, "run", 2, 0))
    report(tmp_path, "producer", 1, answered(1, "run", 1, 1) + answered(7, "run", 2, 1))
    code, out = run(tmp_path)
    assert code == 0
    assert "log run 2: 1 commands, 1 force" in out
    # The same messages claimed for the wrong run do not agree.
    report(tmp_path, "producer", 1, answered(1, "run", 1, 1) + answered(7, "run", 1, 1))
    assert run(tmp_path)[0] == 1


def test_no_run(tmp_path):
    Log().write(tmp_path)
    report(tmp_path, "producer", 1, answered(1, "norun", 0) + answered(2, "norun", 0))
    code, out = run(tmp_path)
    assert code == 0
    assert "log: no run" in out
    report(tmp_path, "producer", 1, answered(1, "norun", 0) + answered(2, "run", 1, 1))
    assert run(tmp_path)[0] == 1


def transcript(directory, exit_line, name="s"):
    (directory / "transcript.txt").write_text(
        f"scenario === other ===\nsupervisor  1.000 ms  exit: 999 inputs logged, 0 timer overruns, "
        f"max force age 1 us, 9 refused messages\nscenario === other: PASS ===\n\n"
        f"scenario === {name} ===\nsupervisor  1.000 ms  {exit_line}\nscenario === {name}: PASS ===\n")


def test_supervisor_totals_agree(tmp_path):
    agreeing(tmp_path)
    report(tmp_path, "producer", 2, answered(1, "refused", 0))
    transcript(tmp_path, "exit: 8 inputs logged, 0 timer overruns, max force age 90 us, 1 refused messages")
    code, out = run(tmp_path)
    assert code == 0
    assert "supervisor refused 1" in out


def test_supervisor_logged_more_than_the_trace_has(tmp_path):
    agreeing(tmp_path)
    transcript(tmp_path, "exit: 9 inputs logged, 0 timer overruns, max force age 90 us, 0 refused messages")
    code, out = run(tmp_path)
    assert code == 1
    assert "supervisor says 9 inputs logged, the trace has 8" in out


def test_supervisor_refused_count_differs(tmp_path):
    agreeing(tmp_path)
    transcript(tmp_path, "exit: 8 inputs logged, 0 timer overruns, max force age 90 us, 3 refused messages")
    code, out = run(tmp_path)
    assert code == 1
    assert "supervisor says 3 refused messages, the reports have 0" in out


def test_log_full(tmp_path):
    agreeing(tmp_path)
    transcript(tmp_path, "exit: 8 inputs logged (LOG INCOMPLETE, later inputs missing), 0 timer overruns, "
                         "max force age 90 us, 0 refused messages")
    code, out = run(tmp_path)
    assert code == 1
    assert "LOG INCOMPLETE" in out
