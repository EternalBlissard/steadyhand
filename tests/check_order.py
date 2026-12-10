#!/usr/bin/env python3
"""Compare the order in which the kernel delivered messages and pulses to the supervisor
with the order of the supervisor's step log, for a scenario captured with tracelogger.

The supervisor writes its own log, so the log cannot prove its own order. The kernel trace
is written by the kernel: for every receive on the supervisor's channel it gives the time,
whether it was a pulse (and its code) or a message (and the sender's pid and the first
bytes, which hold the message type). What each message was beyond its type comes from the
sender's own record, never from the supervisor: the k-th receive from a process is that
process's k-th send (every sender is one thread doing blocking sends).

    tests/check_order.py <dir> <scenario>

reads from <dir>:

    <scenario>.kev.txt       the capture, printed by traceprinter (format: docs/trace.md)
    <scenario>.pids          launcher, supervisor and fixtures: <program> <pid> <report|->
    <scenario>.requests      the launcher's sends: <n> <type> [<role> <pid>]
    <scenario>.*.sent        the fixtures' sends and answers (see check_senders.py)
    <scenario>.trace .times  the supervisor's step log
    transcript.txt           the scenario's section, for the supervisor's REFUSED lines

The expected log is built from the first four alone, by walking the receives in kernel
order (mapping table in docs/trace.md):

  * a run starts at a force sample answered `run` while no run is on (`R`, then its line),
    and ends at the launcher's restart request;
  * tick pulse while a run is on: one tick line (kind 0);
  * fixture message answered `run`: one line of its kind with the same sequence number;
  * producer authorize while a run is on: one replace-session line (kind 4);
  * everything else (status, events, quit, restart, force authorize, connect, disconnect
    pulse, refused, no-run and waiting answers): no line;
  * a producer command answered `norun` while a run is on, with no restart request before
    it, means the run failed on a tick (stale force: the supervisor fails the run on a tick
    and makes no line for it). The failing tick is a tick pulse received after the last
    message answered `run` (any sender) and before that first `norun` command. Exactly one
    tick pulse there: it is the failing tick; it gets no line, and nothing after it gets a
    line until a restart request. None, or more than one, or a force sample received
    between the two: the tick cannot be named and the check stops with
    `kernel order NOT CHECKED: ...`. The tick is never found by looking where the log stops;
  * a fixture's final send without an answer, if the kernel shows it was received, is
    judged by the same rules.

The step log must equal that sequence exactly. The refused receives, in kernel order, must
be the transcript's REFUSED lines by pid. The window is the whole log: marker 1 is the
launcher's first status request (before any fixture exists), marker 2 its quit request.

Fails closed on: a lost trace buffer anywhere in the capture; a missing marker; a receive
from a pid not in .pids; a pulse that is neither the tick nor a disconnect; a message type
that does not match the sender's record; an INCOMPLETE log; a `failed` answer.

Exit 1 with the first disagreement, else the line
`kernel order agrees: <receives> receives, <lines> lines, 0 lost buffers (<n> refused,
<r> runs, <f> failed on a tick)` and one line for each run that failed on a tick: the run,
the receive number and capture line of the failing tick, the number of tick pulses between
the last force receive and it, that force sample's number, and how many commands after it
were answered `norun`. The tick count is reported, not required.

What this shows: for the captured run, the log has one line for every delivery that should
make one, none besides, in the kernel's order across all senders and the tick; for a run
that failed on a tick, that the failing tick and everything after it left no line. What it
does not show: other scenarios; a force sample answered `failed`; a run failed by a bad
force sample; malformed commands; anything about timing. QEMU guest only.
"""
import re
import sys
from pathlib import Path

TICK, COMMAND, FORCE, REPLACE = 0, 1, 3, 4
FIELDS = 28
IO_CONNECT = 0x0100
K_COMMAND, K_FORCE, K_AUTHORIZE, K_RESTART, K_STATUS, K_QUIT, K_EVENTS = range(0x5301, 0x5308)
NO_LINE_REQUESTS = (K_STATUS, K_QUIT, K_EVENTS)
TICK_PULSE = 1           # kTickPulse in supervisor/wrapper.cpp: _PULSE_CODE_MINAVAIL + 1
DISCONNECT_PULSE = 0xDF  # _PULSE_CODE_DISCONNECT (-33) as the byte the trace shows
PROGRAMS = {"producer": (K_COMMAND, COMMAND), "force_fixture": (K_FORCE, FORCE)}
MAX_SHOWN = 12

EVENT = re.compile(r"^t:0x([0-9a-f]+) CPU:(\d+) (\S+)\s+:(\S+)\s*(.*)$")
FIELD = re.compile(r"^\s+(\S+?):(.*)$")
WORDS = re.compile(r"\((0x[0-9a-f]+) (0x[0-9a-f]+) (0x[0-9a-f]+)\)\s*$")


class Receive:
    def __init__(self, t, line):
        self.t, self.line = t, line
        self.pulse = False
        self.sender = None  # pid, messages only
        self.word0 = self.word1 = 0


def read_capture(path, supervisor, errors):
    """Returns (receives of the supervisor in file order, lost buffers)."""
    receives, lost = [], 0
    running, last_buffer = {}, {}
    comm = 0
    current = None  # (Receive, fields) while the continuation lines of a receive are read
    last_t = 0

    def close():
        nonlocal current
        if current is None:
            return
        r, f = current
        current = None
        words = WORDS.search(f.get("rmsg[0]", ""))
        if "rcvid" not in f or words is None:
            errors.append(f"capture line {r.line}: receive without rcvid or message bytes")
            return
        r.pulse = int(f["rcvid"], 16) == 0
        r.word0, r.word1 = int(words.group(1), 16), int(words.group(2), 16)
        if not r.pulse:
            if not f.get("info->pid", "").strip().isdigit():
                errors.append(f"capture line {r.line}: message receive without a sender pid")
                return
            r.sender = int(f["info->pid"])
        receives.append(r)

    with open(path, errors="replace") as fh:
        for n, line in enumerate(fh, 1):
            m = EVENT.match(line)
            if m is None:
                if current is not None:
                    fm = FIELD.match(line)
                    if fm is not None:
                        current[1].setdefault(fm.group(1), fm.group(2).strip())
                continue
            close()
            t, cpu, cls, event, rest = int(m.group(1), 16), m.group(2), m.group(3), m.group(4), m.group(5)
            if cls == "THREAD":
                if event == "THRUNNING":
                    pid = re.search(r"pid:(\d+)", rest)
                    running[cpu] = int(pid.group(1)) if pid else None
            elif cls == "CONTROL":
                if event == "BUFFER":
                    seq = re.search(r"sequence = (\d+)", rest)
                    if seq is None:
                        errors.append(f"capture line {n}: buffer header without a sequence number")
                    else:
                        seq = int(seq.group(1))
                        if cpu in last_buffer and seq != last_buffer[cpu] + 1:
                            lost += max(1, seq - last_buffer[cpu] - 1)
                        last_buffer[cpu] = seq
                elif event == "DROPPED":
                    lost += 1
            elif cls == "COMM":
                if event in ("REC_MESSAGE", "REC_PULSE") and re.search(rf"pid:{supervisor}\b", rest):
                    comm += 1
            elif cls == "KER_EXIT" and event.startswith("MSG_RECEIVEV/") and running.get(cpu) == supervisor:
                if t < last_t:
                    errors.append(f"capture line {n}: receive earlier in time than the one before it")
                last_t = t
                current = (Receive(t, n), {})
                for name, value in re.findall(r"(\S+?):(\S+)", rest):
                    current[1].setdefault(name, value)
    close()
    if not last_buffer:
        errors.append("capture: no trace buffer found (not a traceprinter output?)")
    if comm != len(receives):
        errors.append(f"capture: {comm} deliveries to the supervisor (REC_MESSAGE, REC_PULSE) but "
                      f"{len(receives)} completed receives by it")
    return receives, lost


class Sender:
    """A fixture: its record of sends, consumed one per receive from its pid."""

    def __init__(self, program, pid, report):
        self.program, self.pid, self.report = program, pid, report
        self.type, self.kind = PROGRAMS[program]
        self.sends = []  # (seq, outcome or None)
        self.used = 0


def read_report(path, sender, errors):
    pending = None
    for n, line in enumerate(path.read_text().split("\n")[:-1], 1):
        f = line.split()
        try:
            if f[0] == "S" and len(f) == 2:
                if pending is not None:
                    errors.append(f"{path.name} line {n}: more than one send without an answer")
                pending = int(f[1])
                sender.sends.append((pending, None))
            elif f[0] == "A" and len(f) in (4, 5) and pending == int(f[1]):
                sender.sends[-1] = (pending, f[2])
                pending = None
            else:
                raise ValueError
        except (ValueError, IndexError):
            errors.append(f"{path.name} line {n}: cannot read '{line}'")


def read_pids(directory, scenario, errors):
    """Returns (supervisor pid, launcher pid, {pid: Sender})."""
    supervisor = launcher = None
    senders, seen = {}, set()
    for n, line in enumerate((directory / f"{scenario}.pids").read_text().splitlines(), 1):
        f = line.split()
        if len(f) != 3 or not f[1].isdigit():
            errors.append(f"pids line {n}: cannot read '{line}'")
            continue
        program, pid, report = f[0], int(f[1]), f[2]
        if pid in seen:
            errors.append(f"pids line {n}: pid {pid} appears twice")
        seen.add(pid)
        if program == "supervisor":
            supervisor = pid
        elif program == "launcher":
            launcher = pid
        elif program in PROGRAMS and report != "-" and (directory / report).exists():
            senders[pid] = Sender(program, pid, report)
            read_report(directory / report, senders[pid], errors)
        else:
            errors.append(f"pids line {n}: unknown program or missing report in '{line}'")
    return supervisor, launcher, senders


def read_requests(directory, scenario, errors):
    """[(type, role or None, pid or None)] in send order."""
    out = []
    for n, line in enumerate((directory / f"{scenario}.requests").read_text().splitlines(), 1):
        f = line.split()
        try:
            if int(f[0]) != n or len(f) not in (2, 4):
                raise ValueError
            out.append((int(f[1], 16), f[2] if len(f) == 4 else None, int(f[3]) if len(f) == 4 else None))
        except (ValueError, IndexError):
            errors.append(f"requests line {n}: cannot read '{line}'")
            break
    return out


def read_log(directory, scenario, errors):
    """The step log as comparable items: ("R",), (0,), (1, seq), (3, sample), (4,)."""
    trace = (directory / f"{scenario}.trace").read_text().splitlines()
    times = (directory / f"{scenario}.times").read_text().splitlines()
    if len(trace) != len(times):
        errors.append(f"log: trace has {len(trace)} lines, times has {len(times)}")
    items = []
    for n, (t, tm) in enumerate(zip(trace, times), 1):
        if t == "INCOMPLETE" or tm == "INCOMPLETE":
            errors.append(f"log line {n}: INCOMPLETE, the log is known to be incomplete")
            break
        if t == "R" or tm == "R":
            if t != tm:
                errors.append(f"log line {n}: run start in only one of trace and times")
            items.append(("R",))
            continue
        f, when = t.split(), tm.split()
        if len(f) != FIELDS or len(when) != 2:
            errors.append(f"log line {n}: cannot read (trace {len(f)} fields, times {len(when)})")
            break
        kind = int(f[0])
        if kind == COMMAND:
            items.append((kind, int(f[1])))
        elif kind == FORCE:
            items.append((kind, int(when[1])))
        else:
            items.append((kind,))
    return items


def refused_in_transcript(directory, scenario, errors):
    path = directory / "transcript.txt"
    section = None
    if path.exists():
        section = re.search(rf"^scenario === {re.escape(scenario)} ===$(.*?)^scenario === {re.escape(scenario)}: ",
                            path.read_text(), re.S | re.M)
    if section is None:
        errors.append("transcript: no section for this scenario, REFUSED lines cannot be compared")
        return []
    return [int(p) for p in re.findall(r"^supervisor .*?REFUSED .*? from pid (\d+):", section.group(1), re.M)]


NAMES = {TICK: "tick", COMMAND: "command", FORCE: "force sample", REPLACE: "replace-session", 2: "rejected command"}


def show(item):
    if item is None:
        return "nothing (end)"
    if item == ("R",):
        return "run start (R)"
    name = NAMES.get(item[0], f"kind {item[0]}")
    return f"{name} {item[1]}" if len(item) == 2 else name


def expected_log(receives, launcher, senders, requests, errors):
    """Walk the receives. Returns (expected items, refused pids, receives inside the window,
    runs that failed on a tick, reasons why the order cannot be checked)."""
    out, refused, failures, unchecked = [], [], [], []
    running = False
    failed = None        # the record of a run that failed and has not been restarted since
    runs = 0
    last_run = None      # receive number of the last message answered `run`
    gap_ticks = []       # tick pulses since then, run on: (receive number, capture line, index in `out`)
    gap_force = 0        # force-fixture messages since then that were not answered `run`
    force_sample = None  # the last force sample that got a line, and the tick pulses since
    force_ticks = 0
    producer = force = None
    asked = 0
    first_status = next((i for i, r in enumerate(requests) if r[0] == K_STATUS), None)
    quit_at = next((i for i, r in enumerate(requests) if r[0] == K_QUIT), None)
    opened = closed = None  # index in `receives` of the two markers

    for i, r in enumerate(receives):
        where = f"receive {i + 1} (capture line {r.line})"
        if r.pulse:
            code = r.word1 & 0xFF
            if code == TICK_PULSE:
                if running:
                    gap_ticks.append((i + 1, r.line, len(out)))
                    force_ticks += 1
                    out.append((TICK,))
            elif code != DISCONNECT_PULSE:
                errors.append(f"{where}: pulse with code 0x{code:02x} is neither the tick nor a disconnect")
            continue
        mtype = r.word0 & 0xFFFF
        if r.sender != launcher and r.sender not in senders:
            errors.append(f"{where}: message from pid {r.sender}, which is not in the pids file")
            continue
        if mtype == IO_CONNECT:  # name_open
            continue

        if r.sender == launcher:
            if asked >= len(requests):
                errors.append(f"{where}: a launcher message beyond the {len(requests)} it recorded")
                continue
            rtype, role, pid = requests[asked]
            if rtype != mtype:
                errors.append(f"{where}: kernel shows type 0x{mtype:04x}, the launcher's request "
                              f"{asked + 1} says 0x{rtype:04x}")
            if asked == first_status:
                opened = i
            if asked == quit_at:
                closed = i
            asked += 1
            if rtype == K_RESTART:
                running = False
                failed = None
            elif rtype == K_AUTHORIZE:
                if role == "producer":
                    producer = pid
                    if running:
                        out.append((REPLACE,))
                else:
                    force = pid
            elif rtype not in NO_LINE_REQUESTS:
                errors.append(f"{where}: launcher request of unknown type 0x{rtype:04x}")
            continue

        s = senders[r.sender]
        if opened is None or closed is not None:
            errors.append(f"{where}: message from {s.report} outside the two markers")
        if mtype != s.type:
            errors.append(f"{where}: kernel shows type 0x{mtype:04x} from {s.report}")
        if s.used >= len(s.sends):
            errors.append(f"{where}: a message from {s.report} beyond the {len(s.sends)} it recorded")
            continue
        seq, outcome = s.sends[s.used]
        s.used += 1
        what = f"{where}: {s.report} seq {seq} answered {outcome}"
        if running and s.kind == FORCE and outcome != "run":
            gap_force += 1
        if outcome is None:
            # Received, but the sender was killed before it wrote the answer down.
            authorized = r.sender == (producer if s.kind == COMMAND else force)
            if not authorized:
                refused.append(r.sender)
            elif running:
                out.append((s.kind, seq))
                if s.kind == FORCE:
                    force_sample, force_ticks = seq, 0
            elif s.kind == FORCE:
                errors.append(f"{where}: unanswered force sample outside a run cannot be judged")
        elif outcome == "run":
            if failed is not None:
                errors.append(f"{what}, but run {failed['run']} failed in the kernel order and no "
                              f"restart request followed")
                continue
            if not running:
                if s.kind != FORCE:
                    errors.append(f"{what}, but no run is on in the kernel order")
                running = True
                runs += 1
                out.append(("R",))
            out.append((s.kind, seq))
            last_run, gap_ticks, gap_force = i + 1, [], 0
            if s.kind == FORCE:
                force_sample, force_ticks = seq, 0
        elif outcome == "refused":
            refused.append(r.sender)
        elif outcome == "norun" and s.kind == COMMAND and running:
            # The run failed on a tick somewhere after the last `run` answer.
            running = False
            failed = {"run": runs, "norun": 1}
            between = (f"between the last message answered run (receive {last_run}) and the first "
                       f"command answered norun (receive {i + 1}, capture line {r.line})")
            if gap_force:
                unchecked.append(f"a force sample received {between}; the tick on which run {runs} "
                                 f"failed cannot be named")
            elif len(gap_ticks) != 1:
                unchecked.append(f"{len(gap_ticks)} ticks {between}; the tick on which run {runs} "
                                 f"failed cannot be named")
            else:
                number, line, at = gap_ticks[0]
                del out[at:]  # the failing tick has no line, and nothing received after it has one
                failed.update(receive=number, line=line, ticks=force_ticks - 1, sample=force_sample)
                failures.append(failed)
        elif outcome in ("norun", "waiting"):
            if running:
                errors.append(f"{what}, but a run is on in the kernel order")
            elif failed is not None and outcome == "norun" and s.kind == COMMAND:
                failed["norun"] += 1
        else:
            errors.append(f"{what}: a failure inside the window is outside what this check covers")

    if first_status is None or opened is None:
        errors.append("marker 1 (the launcher's first status request) is not in the capture")
    if quit_at is None or closed is None:
        errors.append("marker 2 (the launcher's quit request) is not in the capture")
    if asked != len(requests):
        errors.append(f"launcher recorded {len(requests)} requests, the kernel shows {asked} received")
    for s in senders.values():
        unanswered = bool(s.sends) and s.sends[-1][1] is None
        if s.used != len(s.sends) and not (unanswered and s.used == len(s.sends) - 1):
            errors.append(f"{s.report}: {len(s.sends)} sends recorded, the kernel shows {s.used} received")
    window = closed - opened + 1 if opened is not None and closed is not None else 0
    return out, refused, window, failures, unchecked


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    directory, scenario = Path(sys.argv[1]), sys.argv[2]
    errors = []
    for suffix in ("kev.txt", "pids", "requests", "trace", "times"):
        if not (directory / f"{scenario}.{suffix}").exists():
            print(f"kernel order NOT CHECKED: {scenario}.{suffix} is missing")
            return 1

    supervisor, launcher, senders = read_pids(directory, scenario, errors)
    if supervisor is None or launcher is None:
        print("kernel order NOT CHECKED: the pids file names no supervisor or no launcher")
        return 1
    requests = read_requests(directory, scenario, errors)
    receives, lost = read_capture(directory / f"{scenario}.kev.txt", supervisor, errors)
    if lost:
        errors.append(f"capture: {lost} lost trace buffer(s); the kernel order is not complete")
    expected, refused, window, failures, unchecked = expected_log(receives, launcher, senders, requests, errors)
    if unchecked:
        # Never a guess: without the failing tick the expected log cannot be built.
        print(f"kernel order NOT CHECKED: {unchecked[0]}")
        for e in errors[:MAX_SHOWN]:
            print(e)
        return 1
    log = read_log(directory, scenario, errors)

    for n in range(max(len(expected), len(log))):
        e = expected[n] if n < len(expected) else None
        found = log[n] if n < len(log) else None
        if e != found:
            errors.append(f"log line {n + 1}: the kernel order expects {show(e)}, the log has {show(found)} "
                          f"(expected {len(expected)} lines, log has {len(log)})")
            break
    said = refused_in_transcript(directory, scenario, errors)
    if said != refused:
        n = next((i for i, (a, b) in enumerate(zip(said, refused)) if a != b), min(len(said), len(refused)))
        errors.append(f"refused: kernel order has {len(refused)} refused receives, the transcript "
                      f"{len(said)} REFUSED lines; first difference at number {n + 1}")

    for e in errors[:MAX_SHOWN]:
        print(e)
    if len(errors) > MAX_SHOWN:
        print(f"... and {len(errors) - MAX_SHOWN} more")
    if errors:
        print(f"kernel order DISAGREES with the log: {len(errors)} problem(s)")
        return 1
    print(f"kernel order agrees: {window} receives, {sum(1 for x in log if x != ('R',))} lines, "
          f"{lost} lost buffers ({len(refused)} refused, {sum(1 for x in log if x == ('R',))} runs, "
          f"{len(failures)} failed on a tick)")
    for f in failures:
        print(f"run {f['run']} failed on a tick: receive {f['receive']} (capture line {f['line']}), "
              f"{f['ticks']} tick pulses between the last force receive (sample {f['sample']}) and it, "
              f"{f['norun']} commands answered norun after it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
