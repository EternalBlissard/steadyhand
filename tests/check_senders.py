#!/usr/bin/env python3
"""Compare what the fixtures say they sent with what the supervisor logged.

The supervisor writes its own log, so the log alone cannot show that it is complete. Each
fixture (producer, force fixture) keeps its own record, one line per message, written by
the fixture process itself:

    S <seq>                              before the send
    A <seq> <outcome> <runId> [<value>]  after the reply

outcome is refused, norun, waiting, failed or run. `run` means the reply said the run was
Running, which is exactly when the supervisor turns the message into a step() input and
logs it. value is the step reply (producer) or the force value sent (force fixture).

    tests/check_senders.py <dir> <scenario>

reads <dir>/<scenario>.trace, <scenario>.times and every <scenario>.<role>.<n>.sent, and
checks, for commands (trace kind 1) and for force samples (trace kind 3) separately:

  * the `run` answers of all fixtures of a role, taken in spawn order, are exactly the
    log's lines of that kind: same run, same sequence number, same value, same order,
    nothing missing and nothing extra. Spawn order is session order: a replaced session
    is never accepted again;
  * a fixture may end with one send that has no answer (it was killed or stopped
    mid-send). That message may or may not be in the log; if it is, it must be the next
    one for that fixture. No other slack is allowed;
  * a log without a run has no `run` answer in any report.

If <dir>/transcript.txt has this scenario's section, the supervisor's own exit line is
compared too: its count of logged inputs against the trace, its count of refused messages
against the reports, and "LOG INCOMPLETE" fails the scenario.

Exit 1 and one line per mismatch, else one line `senders agree` with the counts.

What this shows: fixture records and the log agree on which messages were processed in
each run, and on their order per sender. It does not show the order between senders, or
between a sender and the tick; that needs the kernel trace.
"""
import difflib
import itertools
import re
import sys
from pathlib import Path

COMMAND, FORCE = 1, 3
FIELDS = 28
REPLY_FIELD = 26
OUTCOMES = ("refused", "norun", "waiting", "failed", "run")
KIND_OF_ROLE = {"producer": COMMAND, "force": FORCE}
KIND_NAMES = {COMMAND: "command", FORCE: "force sample"}
MAX_SHOWN = 12


class Report:
    def __init__(self, name, role, index):
        self.name, self.role, self.index = name, role, index
        self.sent = 0
        self.answers = []    # (seq, outcome, run, value or None)
        self.pending = None  # seq of a final send without an answer

    def count(self, *outcomes):
        return sum(1 for a in self.answers if a[1] in outcomes)

    def in_run(self):
        return [a for a in self.answers if a[1] == "run"]


def read_report(path, scenario, errors):
    role, _, index = path.name[len(scenario) + 1:-len(".sent")].rpartition(".")
    rep = Report(f"{role}.{index}", role, int(index) if index.isdigit() else 0)
    if role not in KIND_OF_ROLE or not index.isdigit():
        errors.append(f"{path.name}: not a <role>.<n> report name")
        return rep
    # The fixture is killed, not stopped: a last line without its newline was cut short.
    lines = path.read_text().split("\n")[:-1]
    for n, line in enumerate(lines, 1):
        f = line.split()
        try:
            if f[0] == "S" and len(f) == 2:
                if rep.pending is not None:
                    errors.append(f"{rep.name} line {n}: more than one send without an answer "
                                  f"(seq {rep.pending})")
                rep.pending = int(f[1])
                rep.sent += 1
            elif f[0] == "A" and len(f) in (4, 5) and f[2] in OUTCOMES:
                seq = int(f[1])
                if rep.pending != seq:
                    errors.append(f"{rep.name} line {n}: answer for seq {seq} without its send")
                rep.pending = None
                rep.answers.append((seq, f[2], int(f[3]), int(f[4]) if len(f) == 5 else None))
            else:
                raise ValueError
        except (ValueError, IndexError):
            errors.append(f"{rep.name} line {n}: cannot read '{line}'")
    return rep


def read_log(directory, scenario, errors):
    """Returns ({kind: [(run, seq, value, trace line number)]}, runs, inputs).

    The force list is None when trace and times do not line up: the sample numbers are in
    times, so they can no longer be matched to trace lines.
    """
    trace = (directory / f"{scenario}.trace").read_text().splitlines()
    times = (directory / f"{scenario}.times").read_text().splitlines()
    aligned = len(trace) == len(times)
    if not aligned:
        errors.append(f"log: trace has {len(trace)} lines, times has {len(times)}; "
                      f"force samples not compared")
        times = ["R" if t == "R" else "0 -1" for t in trace]
    items = {COMMAND: [], FORCE: []}
    run = inputs = 0
    for n, (t, tm) in enumerate(zip(trace, times), 1):
        if t == "R" or tm == "R":
            if t != tm:
                errors.append(f"log line {n}: run start in only one of trace and times")
            run += 1
            continue
        f, when = t.split(), tm.split()
        if len(f) != FIELDS:
            errors.append(f"log line {n}: {len(f)} fields, expected {FIELDS}")
            break
        inputs += 1
        if run == 0:
            errors.append(f"log line {n}: input before the first run start")
        kind = int(f[0])
        if kind == COMMAND:
            items[COMMAND].append((run, int(f[1]), int(f[REPLY_FIELD]), n))
        elif kind == FORCE:
            if len(when) < 2:
                errors.append(f"log line {n}: times has no sample number for this force line")
                break
            items[FORCE].append((run, int(when[1]), int(f[1]), n))
    if not aligned:
        items[FORCE] = None
    return items, run, inputs


def expected(reports, claims, log):
    """The lines the reports say must be in the log: [(run, seq, value, who)]."""
    out = []
    for rep, claim in zip(reports, claims):
        out += [(run, seq, value, rep.name) for seq, _, run, value in rep.in_run()]
        if claim:
            # Unanswered send taken to be in the log: its run and value are not known to
            # the fixture, so they are read from the log line at that place.
            at = log[len(out)] if len(out) < len(log) else (None, None, None)
            out.append((at[0], rep.pending, at[2], rep.name + ", unanswered"))
    return out


def differences(exp, log, kind):
    a, b = [e[:3] for e in exp], [entry[:3] for entry in log]
    if a == b:
        return []
    what, value = KIND_NAMES[kind], "reply" if kind == COMMAND else "value"
    out = []
    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if tag == "equal":
            continue
        for run, seq, val, who in exp[i1:i2]:
            out.append(f"{what} missing from the log: seq {seq}, run {run}, {value} {val} ({who})")
        for run, seq, val, line in log[j1:j2]:
            out.append(f"{what} in the log that no fixture reports: seq {seq}, run {run}, "
                       f"{value} {val} (trace line {line})")
    return out


def compare(reports, log, kind):
    """Try every choice of which unanswered sends are in the log; keep the best.

    Returns (mismatches, number of unanswered sends found in the log).
    """
    pending = [rep.pending is not None for rep in reports]
    best = None
    for choice in itertools.product(*[(False, True) if p else (False,) for p in pending]):
        found = differences(expected(reports, choice, log), log, kind)
        if best is None or len(found) < len(best[0]):
            best = (found, sum(choice))
        if not found:
            break
    return best


def supervisor_exit(directory, scenario):
    """(inputs logged, refused messages, log full) from the transcript, or None."""
    path = directory / "transcript.txt"
    if not path.exists():
        return None
    section = re.search(rf"^scenario === {re.escape(scenario)} ===$(.*?)^scenario === {re.escape(scenario)}: ",
                        path.read_text(), re.S | re.M)
    if section is None:
        return None
    m = re.search(r"exit: (\d+) inputs logged(.*?), .*?(\d+) refused messages", section.group(1))
    if m is None:
        return None
    return int(m.group(1)), int(m.group(3)), "LOG INCOMPLETE" in m.group(2)


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    directory, scenario = Path(sys.argv[1]), sys.argv[2]
    errors = []
    log, runs, inputs = read_log(directory, scenario, errors)
    reports = sorted((read_report(p, scenario, errors) for p in directory.glob(f"{scenario}.*.sent")),
                     key=lambda r: (r.role, r.index))

    parts = []
    unanswered = unanswered_in_log = 0
    for role, kind in KIND_OF_ROLE.items():
        mine = [r for r in reports if r.role == role]
        found, claimed = compare(mine, log[kind], kind) if log[kind] is not None else ([], 0)
        errors += found
        unanswered += sum(r.pending is not None for r in mine)
        unanswered_in_log += claimed
        if mine:
            other = "no-run" if kind == COMMAND else "waiting"
            parts.append(f"{role} x{len(mine)} sent {sum(r.sent for r in mine)}, "
                         f"in-run {sum(len(r.in_run()) for r in mine)}, "
                         f"refused {sum(r.count('refused') for r in mine)}, "
                         f"{other} {sum(r.count('norun', 'waiting') for r in mine)}, "
                         f"failed {sum(r.count('failed') for r in mine)}")
    for run in range(1, runs + 1):
        parts.append(f"log run {run}: {sum(1 for e in log[COMMAND] if e[0] == run)} commands, "
                     f"{sum(1 for e in log[FORCE] or [] if e[0] == run)} force")
    if runs == 0:
        parts.append("log: no run")
    parts.append(f"unanswered sends {unanswered} ({unanswered_in_log} in the log)")

    said = supervisor_exit(directory, scenario)
    if said is not None:
        logged, refused, full = said
        if full:
            errors.append("supervisor printed LOG INCOMPLETE: the log is known to be incomplete")
        if logged != inputs:
            errors.append(f"supervisor says {logged} inputs logged, the trace has {inputs}")
        reported = sum(r.count("refused") for r in reports)
        if not reported <= refused <= reported + unanswered - unanswered_in_log:
            errors.append(f"supervisor says {refused} refused messages, the reports have {reported}")
        parts.append(f"supervisor refused {refused}")

    for e in errors[:MAX_SHOWN]:
        print(e)
    if len(errors) > MAX_SHOWN:
        print(f"... and {len(errors) - MAX_SHOWN} more")
    if errors:
        print(f"senders DISAGREE with the log: {len(errors)} mismatch(es)")
        return 1
    print("senders agree: " + "; ".join(parts))
    return 0


if __name__ == "__main__":
    sys.exit(main())
