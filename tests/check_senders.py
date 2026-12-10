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

A producer that registers windows (`producer -R`, source receipts) also writes

    A <seq> run <runId> <reply> <admission>  the msg::Admission number as a last field
    G <n> <lastHop>                          before its n-th registration
    H <n> <result> <receiptId>               after: refused, or the msg::Registered number

The real pipeline's source, emg-resmgr (`-R -r`), writes a record of role `source` with G
and H lines only, by its worker thread; there result may also be `failed` (the send failed
with another error than EPERM: whether the supervisor counted it is not known, so it is
treated like a send without an answer). The classifier's `run` answers carry the admission
field as the producer fixture's do.

A `run` answer with admission 0 (not checked) or 1 (admitted), or without the field (an
older record), is a command line of the log (trace kind 1). One with admission 2
to 7 is a command that was not admitted: the supervisor hands step() the input `rejected`
(trace kind 2), whose log line carries no sequence number, and answers reply 3.

    tests/check_senders.py <dir> <scenario>

reads <dir>/<scenario>.trace, <scenario>.times and every <scenario>.<role>.<n>.sent, and
checks, for commands (trace kinds 1 and 2, as one sequence) and for force samples (trace
kind 3) separately:

  * the `run` answers of all fixtures of a role, taken in spawn order, are exactly the
    log's lines of that kind: same run, same sequence number, same value, same order,
    nothing missing and nothing extra. Spawn order is session order: a replaced session
    is never accepted again. A rejected line is matched by its run, its reply and its
    place among the commands; it has no sequence number to compare. A rejected line that
    no record claims is a mismatch;
  * a fixture may end with one send that has no answer (it was killed or stopped
    mid-send). That message may or may not be in the log; if it is, it must be the next
    one for that fixture. No other slack is allowed;
  * a log without a run has no `run` answer in any report.

If <dir>/transcript.txt has this scenario's section, the supervisor's own exit line is
compared too: its count of logged inputs against the trace, its count of refused messages
against the reports (refused commands, samples and registrations), and "LOG INCOMPLETE"
fails the scenario. If the section has the line `receipts at exit:`, its three counts are
compared with the records: registered with the `H` lines of result 0, registrations not
stored with the `H` lines of result 1 to 6, commands not admitted with the answers of
admission 2 to 7. A fixture's one unanswered final send may be a registration; then the
count it would have added to may be one higher, as for a refused message. The records of
all roles are added up: in a launcher run the registrations are in the source's record,
the commands not admitted in the classifiers'.

Exit 1 and one line per mismatch, else one line `senders agree` with the counts.

What this shows: fixture records and the log agree on which messages were processed in
each run, and on their order per sender. It does not show the order between senders, or
between a sender and the tick; that needs the kernel trace.

What is not compared for receipts: a registration is not a step() input and has no log
line, so registrations are compared as three totals only, not one by one and not in
order; which reason a command was not admitted for is in the record only (the scenario
`receipts` checks it there), the log line is the same for all six. A wrong-length command
is a rejected line too, with admission 0; no fixture sends one.
"""
import difflib
import itertools
import re
import sys
from pathlib import Path

COMMAND, REJECTED, FORCE = 1, 2, 3
REPLY_REJECTED = 3      # steadyhand::Reply::Rejected
NOT_ADMITTED = range(2, 8)  # msg::Admission: Missing .. NotIncreasing
FIELDS = 28
REPLY_FIELD = 26
OUTCOMES = ("refused", "norun", "waiting", "failed", "run")
KIND_OF_ROLE = {"producer": COMMAND, "force": FORCE}
ROLES = ("producer", "force", "source")
REGISTERS = ("producer", "source")   # roles whose record may hold G and H lines
KIND_NAMES = {COMMAND: "command", FORCE: "force sample"}
MAX_SHOWN = 12


class Report:
    def __init__(self, name, role, index):
        self.name, self.role, self.index = name, role, index
        self.sent = 0
        self.answers = []    # (seq, outcome, run, value or None, admission or None)
        self.pending = None  # seq of a final send without an answer
        self.registrations = 0      # G lines
        self.registered = []        # H lines: "refused" or the msg::Registered number
        self.pending_reg = None     # n of a final registration without an answer
        self.reg_failed = 0         # H lines with result `failed`

    def count(self, *outcomes):
        return sum(1 for a in self.answers if a[1] in outcomes)

    def in_run(self):
        return [a for a in self.answers if a[1] == "run"]

    def not_admitted(self):
        return sum(1 for a in self.answers if a[1] == "run" and a[4] in NOT_ADMITTED)

    def stored(self):
        return sum(1 for r in self.registered if r == 0)

    def not_stored(self):
        return sum(1 for r in self.registered if r != "refused" and r != 0)

    def reg_refused(self):
        return sum(1 for r in self.registered if r == "refused")


def read_report(path, scenario, errors):
    role, _, index = path.name[len(scenario) + 1:-len(".sent")].rpartition(".")
    rep = Report(f"{role}.{index}", role, int(index) if index.isdigit() else 0)
    if role not in ROLES or not index.isdigit():
        errors.append(f"{path.name}: not a <role>.<n> report name")
        return rep
    # The fixture is killed, not stopped: a last line without its newline was cut short.
    lines = path.read_text().split("\n")[:-1]
    for n, line in enumerate(lines, 1):
        f = line.split()
        try:
            if f[0] in ("S", "G") and len(f) == (2 if f[0] == "S" else 3):
                if rep.pending is not None or rep.pending_reg is not None:
                    errors.append(f"{rep.name} line {n}: more than one send without an answer "
                                  f"({'seq ' + str(rep.pending) if rep.pending is not None else 'registration ' + str(rep.pending_reg)})")
                    rep.pending = rep.pending_reg = None
                if f[0] == "S":
                    if role not in KIND_OF_ROLE:
                        raise ValueError
                    rep.pending = int(f[1])
                    rep.sent += 1
                else:
                    if role not in REGISTERS:
                        raise ValueError
                    rep.pending_reg = int(f[1])
                    int(f[2])
                    rep.registrations += 1
            elif f[0] == "A" and len(f) in (4, 5) and f[2] in OUTCOMES and role in KIND_OF_ROLE:
                seq = int(f[1])
                if rep.pending != seq:
                    errors.append(f"{rep.name} line {n}: answer for seq {seq} without its send")
                rep.pending = None
                rep.answers.append((seq, f[2], int(f[3]), int(f[4]) if len(f) == 5 else None, None))
            elif f[0] == "A" and len(f) == 6 and f[2] == "run" and role == "producer":
                seq, reply, admission = int(f[1]), int(f[4]), int(f[5])
                if rep.pending != seq:
                    errors.append(f"{rep.name} line {n}: answer for seq {seq} without its send")
                rep.pending = None
                if admission not in range(0, 8):
                    raise ValueError
                if admission in NOT_ADMITTED and reply != REPLY_REJECTED:
                    errors.append(f"{rep.name} line {n}: seq {seq} not admitted (admission {admission}) "
                                  f"but answered reply {reply}, not {REPLY_REJECTED}")
                rep.answers.append((seq, "run", int(f[3]), reply, admission))
            elif f[0] == "H" and len(f) == 4 and role in REGISTERS:
                reg = int(f[1])
                if rep.pending_reg != reg:
                    errors.append(f"{rep.name} line {n}: answer for registration {reg} without its send")
                rep.pending_reg = None
                int(f[3])
                if f[2] == "failed" and role == "source":
                    rep.reg_failed += 1
                    continue
                result = "refused" if f[2] == "refused" else int(f[2])
                if result != "refused" and result not in range(0, 7):
                    raise ValueError
                rep.registered.append(result)
            else:
                raise ValueError
        except (ValueError, IndexError):
            errors.append(f"{rep.name} line {n}: cannot read '{line}'")
    return rep


def read_log(directory, scenario, errors):
    """Returns ({kind: [(run, seq, value, trace line number)]}, runs, inputs).

    The command list holds the rejected lines (trace kind 2) too, in log order, with seq
    None. The force list is None when trace and times do not line up: the sample numbers
    are in times, so they can no longer be matched to trace lines.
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
        elif kind == REJECTED:
            items[COMMAND].append((run, None, int(f[REPLY_FIELD]), n))
        elif kind == FORCE:
            if len(when) < 2:
                errors.append(f"log line {n}: times has no sample number for this force line")
                break
            items[FORCE].append((run, int(when[1]), int(f[1]), n))
    if not aligned:
        items[FORCE] = None
    return items, run, inputs


def expected(reports, claims, log):
    """The lines the reports say must be in the log: [(run, seq, value, who)].

    A command that was not admitted is a rejected line: no sequence number, reply 3.
    """
    out = []
    for rep, claim in zip(reports, claims):
        for seq, _, run, value, admission in rep.in_run():
            if admission in NOT_ADMITTED:
                out.append((run, None, REPLY_REJECTED, rep.name))
            else:
                out.append((run, seq, value, rep.name))
        if claim:
            # Unanswered send taken to be in the log: its run and value are not known to
            # the fixture, so they are read from the log line at that place. So is whether
            # it was admitted: a rejected line there has no sequence number to hold it to.
            at = log[len(out)] if len(out) < len(log) else (None, rep.pending, None)
            out.append((at[0], rep.pending if at[1] is not None else None, at[2], rep.name + ", unanswered"))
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
            if kind == COMMAND and seq is None:
                out.append(f"rejected line missing from the log: a command not admitted, run {run}, "
                           f"{value} {val} ({who})")
            else:
                out.append(f"{what} missing from the log: seq {seq}, run {run}, {value} {val} ({who})")
        for run, seq, val, line in log[j1:j2]:
            if kind == COMMAND and seq is None:
                out.append(f"rejected line in the log that no fixture reports: run {run}, "
                           f"{value} {val} (trace line {line})")
            else:
                out.append(f"{what} in the log that no fixture reports: seq {seq}, run {run}, "
                           f"{value} {val} (trace line {line})")
    return out


def compare(reports, log, kind):
    """Try every choice of which unanswered sends are in the log; keep the best.

    Returns (mismatches, number of unanswered sends found in the log, number of those
    found there as a rejected line).
    """
    pending = [rep.pending is not None for rep in reports]
    best = None
    for choice in itertools.product(*[(False, True) if p else (False,) for p in pending]):
        exp = expected(reports, choice, log)
        found = differences(exp, log, kind)
        if best is None or len(found) < len(best[0]):
            rejected = sum(1 for e in exp if e[1] is None and e[3].endswith(", unanswered"))
            best = (found, sum(choice), rejected if kind == COMMAND else 0)
        if not found:
            break
    return best


def supervisor_exit(directory, scenario):
    """(inputs logged, refused messages, log full, receipt counts) from the transcript, or None.

    receipt counts: (registered, registrations not stored, commands not admitted), or None
    when the section has no `receipts at exit:` line.
    """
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
    r = re.search(r"receipts at exit: .*?(\d+) registered, (\d+) registrations not stored, "
                  r"(\d+) commands not admitted", section.group(1))
    return (int(m.group(1)), int(m.group(3)), "LOG INCOMPLETE" in m.group(2),
            tuple(map(int, r.groups())) if r is not None else None)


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
    unanswered = unanswered_in_log = unanswered_rejected = 0
    for role, kind in KIND_OF_ROLE.items():
        mine = [r for r in reports if r.role == role]
        found, claimed, rejected = compare(mine, log[kind], kind) if log[kind] is not None else ([], 0, 0)
        errors += found
        unanswered += sum(r.pending is not None for r in mine)
        unanswered_in_log += claimed
        unanswered_rejected += rejected
        if mine:
            other = "no-run" if kind == COMMAND else "waiting"
            parts.append(f"{role} x{len(mine)} sent {sum(r.sent for r in mine)}, "
                         f"in-run {sum(len(r.in_run()) for r in mine)}, "
                         f"refused {sum(r.count('refused') for r in mine)}, "
                         f"{other} {sum(r.count('norun', 'waiting') for r in mine)}, "
                         f"failed {sum(r.count('failed') for r in mine)}")
    registrations = sum(r.registrations for r in reports)
    stored = sum(r.stored() for r in reports)
    not_stored = sum(r.not_stored() for r in reports)
    reg_refused = sum(r.reg_refused() for r in reports)
    not_admitted = sum(r.not_admitted() for r in reports)
    reg_failed = sum(r.reg_failed for r in reports)
    unanswered_regs = sum(r.pending_reg is not None for r in reports) + reg_failed
    unanswered += unanswered_regs
    if registrations or not_admitted:
        parts.append(f"registrations {registrations} (stored {stored}, not stored {not_stored}, "
                     f"refused {reg_refused}{f', failed {reg_failed}' if reg_failed else ''}), "
                     f"commands not admitted {not_admitted}")
    for run in range(1, runs + 1):
        rejected = sum(1 for e in log[COMMAND] if e[0] == run and e[1] is None)
        parts.append(f"log run {run}: {sum(1 for e in log[COMMAND] if e[0] == run and e[1] is not None)} commands, "
                     f"{sum(1 for e in log[FORCE] or [] if e[0] == run)} force"
                     + (f", {rejected} rejected" if rejected else ""))
    if runs == 0:
        parts.append("log: no run")
    parts.append(f"unanswered sends {unanswered} ({unanswered_in_log} in the log)")

    said = supervisor_exit(directory, scenario)
    if said is not None:
        logged, refused, full, receipts = said
        if full:
            errors.append("supervisor printed LOG INCOMPLETE: the log is known to be incomplete")
        if logged != inputs:
            errors.append(f"supervisor says {logged} inputs logged, the trace has {inputs}")
        reported = sum(r.count("refused") for r in reports) + reg_refused
        if not reported <= refused <= reported + unanswered - unanswered_in_log:
            errors.append(f"supervisor says {refused} refused messages, the reports have {reported}")
        parts.append(f"supervisor refused {refused}")
        if receipts is not None:
            # An unanswered registration may have been stored or not; an unanswered command
            # found in the log as a rejected line may be one that was not admitted.
            for name, count, have, slack in (
                    ("registered", receipts[0], stored, unanswered_regs),
                    ("registrations not stored", receipts[1], not_stored, unanswered_regs),
                    ("commands not admitted", receipts[2], not_admitted, unanswered_rejected)):
                if not have <= count <= have + slack:
                    errors.append(f"supervisor says {count} {name}, the reports have {have}")
            if any(receipts) or registrations or not_admitted:
                parts.append(f"supervisor receipts: {receipts[0]} registered, {receipts[1]} not stored, "
                             f"{receipts[2]} not admitted")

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
