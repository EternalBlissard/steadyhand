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


# ---- source receipts: commands that were not admitted, and the registration counts ----

REJECTED = 3
RECEIPTS_EXIT = "exit: 9 inputs logged, 0 timer overruns, max force age 90 us, 0 refused messages"


def rejected_line():
    return trace_line(2, 0, REJECTED)


def cited(seq, run, reply, admission):
    return [f"S {seq}", f"A {seq} run {run} {reply} {admission}"]


def registration(n, hop, result, receipt_id=0):
    return [f"G {n} {hop}", f"H {n} {result} {receipt_id}"]


def with_receipts(directory, producer=None):
    """One run of a producer that registers: commands 1 and 4 admitted, 2 (no receipt cited)
    and 3 (used) not admitted, command 5 admitted and rejected by step(); one registration
    not stored."""
    log = Log().start(1).command(1)._add(rejected_line()).tick()._add(rejected_line()).command(4).force(2)
    log.command(5, REJECTED).tick()
    log.write(directory)
    report(directory, "force", 1, answered(1, "run", 1, 0) + answered(2, "run", 1, 0))
    report(directory, "producer", 1, producer if producer is not None else
           registration(1, 1, 0, 1) + cited(1, 1, ACCEPTED, 1) +
           registration(2, 2, 0, 2) + cited(2, 1, REJECTED, 2) +
           cited(3, 1, REJECTED, 4) +
           registration(3, 3, 0, 3) + cited(4, 1, ACCEPTED, 1) +
           registration(4, 3, 3) +
           registration(5, 4, 0, 4) + cited(5, 1, REJECTED, 1))
    return log


def receipts_transcript(directory, registered=4, not_stored=1, not_admitted=2, exit_line=RECEIPTS_EXIT):
    transcript(directory, f"receipts at exit: required, {registered} registered, {not_stored} registrations "
                          f"not stored, {not_admitted} commands not admitted\nsupervisor  2.000 ms  {exit_line}")


def test_receipts_agree(tmp_path):
    with_receipts(tmp_path)
    receipts_transcript(tmp_path)
    code, out = run(tmp_path)
    assert code == 0, out
    assert "producer x1 sent 5, in-run 5" in out
    assert "registrations 5 (stored 4, not stored 1, refused 0), commands not admitted 2" in out
    assert "log run 1: 3 commands, 2 force, 2 rejected" in out
    assert "supervisor receipts: 4 registered, 1 not stored, 2 not admitted" in out


def test_receipts_agree_without_a_transcript(tmp_path):
    with_receipts(tmp_path)
    code, out = run(tmp_path)
    assert code == 0, out
    assert "commands not admitted 2" in out
    assert "supervisor receipts" not in out


def test_rejected_line_removed(tmp_path):
    log = with_receipts(tmp_path)
    drop(log, log.trace.index(rejected_line())).write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "rejected line missing from the log: a command not admitted, run 1" in out
    assert "1 mismatch(es)" in out


def test_rejected_line_added(tmp_path):
    with_receipts(tmp_path)._add(rejected_line()).write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "rejected line in the log that no fixture reports: run 1" in out


def test_rejected_line_moved(tmp_path):
    log = with_receipts(tmp_path)
    a, b = log.trace.index(trace_line(1, 1, ACCEPTED)), log.trace.index(rejected_line())
    log.trace[a], log.trace[b] = log.trace[b], log.trace[a]
    log.write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "DISAGREE" in out


def test_rejected_line_in_place_of_an_admitted_command(tmp_path):
    log = with_receipts(tmp_path)
    log.trace[log.trace.index(trace_line(1, 4, ACCEPTED))] = rejected_line()
    log.write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "command missing from the log: seq 4, run 1" in out
    assert "rejected line in the log that no fixture reports" in out


def test_rejected_line_that_no_record_claims(tmp_path):
    # A record without the admission field (the classifier's) claims command lines only.
    agreeing(tmp_path)._add(rejected_line()).write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "rejected line in the log that no fixture reports: run 1" in out


def test_not_admitted_but_not_answered_rejected(tmp_path):
    with_receipts(tmp_path, registration(1, 1, 0, 1) + cited(1, 1, ACCEPTED, 1) +
                  registration(2, 2, 0, 2) + cited(2, 1, ACCEPTED, 2) + cited(3, 1, REJECTED, 4) +
                  registration(3, 3, 0, 3) + cited(4, 1, ACCEPTED, 1) + registration(4, 3, 3) +
                  registration(5, 4, 0, 4) + cited(5, 1, REJECTED, 1))
    code, out = run(tmp_path)
    assert code == 1
    assert "seq 2 not admitted (admission 2) but answered reply 1, not 3" in out


def test_admitted_command_rejected_by_step_is_a_command_line(tmp_path):
    # Command 5 of with_receipts: admission 1, reply 3. Claimed as not admitted it disagrees.
    log = with_receipts(tmp_path)
    log.trace[log.trace.index(trace_line(1, 5, REJECTED))] = rejected_line()
    log.write(tmp_path)
    code, out = run(tmp_path)
    assert code == 1
    assert "command missing from the log: seq 5, run 1, reply 3" in out


def test_registered_count_off_by_one(tmp_path):
    with_receipts(tmp_path)
    for said in (3, 5):
        receipts_transcript(tmp_path, registered=said)
        code, out = run(tmp_path)
        assert code == 1
        assert f"supervisor says {said} registered, the reports have 4" in out
        assert "1 mismatch(es)" in out


def test_not_stored_count_off_by_one(tmp_path):
    with_receipts(tmp_path)
    for said in (0, 2):
        receipts_transcript(tmp_path, not_stored=said)
        code, out = run(tmp_path)
        assert code == 1
        assert f"supervisor says {said} registrations not stored, the reports have 1" in out


def test_not_admitted_count_off_by_one(tmp_path):
    with_receipts(tmp_path)
    for said in (1, 3):
        receipts_transcript(tmp_path, not_admitted=said)
        code, out = run(tmp_path)
        assert code == 1
        assert f"supervisor says {said} commands not admitted, the reports have 2" in out


def test_refused_registration_counts_as_a_refused_message(tmp_path):
    with_receipts(tmp_path)
    report(tmp_path, "producer", 2, registration(1, 1, "refused") + answered(1, "refused", 0))
    receipts_transcript(tmp_path, exit_line=RECEIPTS_EXIT.replace("0 refused", "2 refused"))
    code, out = run(tmp_path)
    assert code == 0, out
    assert "registrations 6 (stored 4, not stored 1, refused 1)" in out
    assert "supervisor refused 2" in out
    receipts_transcript(tmp_path, exit_line=RECEIPTS_EXIT.replace("0 refused", "1 refused"))
    code, out = run(tmp_path)
    assert code == 1
    assert "supervisor says 1 refused messages, the reports have 2" in out


def test_unanswered_registration(tmp_path):
    with_receipts(tmp_path)
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("G 6 5\n")
    for said, code_wanted in ((4, 0), (5, 0), (6, 1)):
        receipts_transcript(tmp_path, registered=said)
        code, out = run(tmp_path)
        assert code == code_wanted, out
    assert "supervisor says 6 registered, the reports have 4" in out
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("S 6\n")
    code, out = run(tmp_path)
    assert code == 1
    assert "more than one send without an answer (registration 6)" in out


def test_unanswered_command_found_as_a_rejected_line(tmp_path):
    with_receipts(tmp_path)._add(rejected_line()).write(tmp_path)
    with (tmp_path / "s.producer.1.sent").open("a") as fh:
        fh.write("S 6\n")
    for said, code_wanted in ((2, 0), (3, 0), (4, 1)):
        receipts_transcript(tmp_path, not_admitted=said,
                            exit_line=RECEIPTS_EXIT.replace("9 inputs", "10 inputs"))
        code, out = run(tmp_path)
        assert code == code_wanted, out
        assert code == 1 or "unanswered sends 1 (1 in the log)" in out
    assert "supervisor says 4 commands not admitted, the reports have 2" in out


def test_registration_answer_without_its_send(tmp_path):
    with_receipts(tmp_path, registration(1, 1, 0, 1) + cited(1, 1, ACCEPTED, 1) + ["H 2 0 2"])
    code, out = run(tmp_path)
    assert code == 1
    assert "answer for registration 2 without its send" in out


def test_old_record_without_the_admission_field_reads_as_before(tmp_path):
    # Five fields (a record written before the admission field, and a producer without -R) next to a zero count line.
    agreeing(tmp_path)
    receipts_transcript(tmp_path, registered=0, not_stored=0, not_admitted=0,
                        exit_line="exit: 8 inputs logged, 0 timer overruns, max force age 90 us, 0 refused messages")
    code, out = run(tmp_path)
    assert code == 0, out
    assert "producer x1 sent 4, in-run 3, refused 0, no-run 1" in out
    assert "log run 1: 3 commands, 4 force;" in out
    assert "registrations" not in out and "supervisor receipts" not in out
    receipts_transcript(tmp_path, registered=1, not_stored=0, not_admitted=0,
                        exit_line="exit: 8 inputs logged, 0 timer overruns, max force age 90 us, 0 refused messages")
    code, out = run(tmp_path)
    assert code == 1
    assert "supervisor says 1 registered, the reports have 0" in out


# ---- the real pipeline: the source (emg-resmgr) registers, the classifier cites ----

def launcher_run(directory, source=None, producer=None):
    """Windows ending at hops 4 to 8. Hop 4 is registered before the run (not stored, no
    command in the run); 5 and 6 are admitted; 7 is cited too late (expired); 8 admitted."""
    log = Log().start(1).command(1).command(2)._add(rejected_line()).force(2).command(4).tick()
    log.write(directory)
    report(directory, "force", 1, answered(1, "run", 1, 0) + answered(2, "run", 1, 0))
    report(directory, "source", 1, source if source is not None else
           registration(1, 4, 1) + registration(2, 5, 0, 1) + registration(3, 6, 0, 2) +
           registration(4, 7, 0, 3) + registration(5, 8, 0, 4))
    report(directory, "producer", 1, producer if producer is not None else
           cited(1, 1, ACCEPTED, 1) + cited(2, 1, ACCEPTED, 1) + cited(3, 1, REJECTED, 5) + cited(4, 1, ACCEPTED, 1))
    return log


LAUNCHER_EXIT = "exit: 7 inputs logged, 0 timer overruns, max force age 90 us, 0 refused messages"


def test_source_record_and_classifier_record_agree(tmp_path):
    launcher_run(tmp_path)
    receipts_transcript(tmp_path, registered=4, not_stored=1, not_admitted=1, exit_line=LAUNCHER_EXIT)
    code, out = run(tmp_path)
    assert code == 0, out
    assert "producer x1 sent 4, in-run 4" in out
    assert "registrations 5 (stored 4, not stored 1, refused 0), commands not admitted 1" in out
    assert "log run 1: 3 commands, 2 force, 1 rejected" in out
    assert "supervisor receipts: 4 registered, 1 not stored, 1 not admitted" in out


def test_source_registered_count_differs(tmp_path):
    launcher_run(tmp_path)
    receipts_transcript(tmp_path, registered=5, not_stored=1, not_admitted=1, exit_line=LAUNCHER_EXIT)
    code, out = run(tmp_path)
    assert code == 1
    assert "supervisor says 5 registered, the reports have 4" in out


def test_source_record_holds_no_commands(tmp_path):
    launcher_run(tmp_path, source=registration(1, 4, 0, 1) + answered(1, "run", 1, 1))
    code, out = run(tmp_path)
    assert code == 1
    assert "source.1 line 3: cannot read 'S 1'" in out
    assert "source.1 line 4: cannot read 'A 1 run 1 1'" in out


def test_force_record_holds_no_registrations(tmp_path):
    launcher_run(tmp_path)
    report(tmp_path, "force", 1, registration(1, 4, 0, 1) + answered(1, "run", 1, 0) + answered(2, "run", 1, 0))
    code, out = run(tmp_path)
    assert code == 1
    assert "force.1 line 1: cannot read 'G 1 4'" in out


def test_source_refused_registration_counts_as_a_refused_message(tmp_path):
    launcher_run(tmp_path, source=registration(1, 4, "refused") + registration(2, 5, 0, 1) + registration(3, 6, 0, 2) +
                 registration(4, 7, 0, 3) + registration(5, 8, 0, 4))
    receipts_transcript(tmp_path, registered=4, not_stored=0, not_admitted=1,
                        exit_line=LAUNCHER_EXIT.replace("0 refused", "1 refused"))
    code, out = run(tmp_path)
    assert code == 0, out
    assert "registrations 5 (stored 4, not stored 0, refused 1)" in out
    receipts_transcript(tmp_path, registered=4, not_stored=0, not_admitted=1, exit_line=LAUNCHER_EXIT)
    code, out = run(tmp_path)
    assert code == 1
    assert "supervisor says 0 refused messages, the reports have 1" in out


def test_source_failed_registration_is_like_one_without_an_answer(tmp_path):
    # The send failed: the supervisor may or may not have counted it, in either count.
    launcher_run(tmp_path, source=registration(1, 4, 1) + registration(2, 5, 0, 1) + registration(3, 6, 0, 2) +
                 registration(4, 7, 0, 3) + registration(5, 8, 0, 4) + registration(6, 9, "failed"))
    for said, code_wanted in ((4, 0), (5, 0), (6, 1)):
        receipts_transcript(tmp_path, registered=said, not_stored=1, not_admitted=1, exit_line=LAUNCHER_EXIT)
        code, out = run(tmp_path)
        assert code == code_wanted, out
        assert code == 1 or "registrations 6 (stored 4, not stored 1, refused 0, failed 1)" in out
    assert "supervisor says 6 registered, the reports have 4" in out


def test_failed_is_not_a_result_in_a_producer_record(tmp_path):
    with_receipts(tmp_path, registration(1, 1, "failed") + cited(1, 1, ACCEPTED, 1))
    code, out = run(tmp_path)
    assert code == 1
    assert "producer.1 line 2: cannot read 'H 1 failed 0'" in out


def test_source_unanswered_registration_at_the_kill(tmp_path):
    launcher_run(tmp_path)
    with (tmp_path / "s.source.1.sent").open("a") as fh:
        fh.write("G 6 9\n")
    for said, code_wanted in ((4, 0), (5, 0), (6, 1)):
        receipts_transcript(tmp_path, registered=said, not_stored=1, not_admitted=1, exit_line=LAUNCHER_EXIT)
        code, out = run(tmp_path)
        assert code == code_wanted, out
