#!/usr/bin/env python3
"""Distributions of the timing quantities of a measurement series (qnx/measure.sh).

    tests/measure_report.py [--tick-ms <n>] <series dir>
    tests/measure_report.py --verdict <run dir>

A series directory holds run<N>/ directories and, optionally, clock_probe.txt and series.txt.
A run directory holds host.txt (written by qnx/measure.sh: the host's `free -m` lines before
and after the run) and the records of one audit run of the launcher under one prefix:

    <p>.trace <p>.times        the supervisor's step log (supervisor/wrapper.cpp)
    <p>.meas                   `start <ns>`, then `<sampleSeq> <ageUs>` per force input and, from a
                               supervisor that writes them, `c <seq> <admission> <ageUs> <behind>`
                               per command input, in the order of the step log, wherever in the
                               file they stand (a .meas with no
                               `c` line is an earlier series: read as before, no table 3e or 3f)
    <p>.force.1.meas           hand-sim's `M <sampleSeq> <timestampNs> <replyNs> <outcome>
                               <runId> <generation>` lines (hand-sim/main.cpp, -m)
    <p>.producer.<n>.sent      each classifier's send record (S and A lines)
    <p>.producer.<n>.windows   each classifier's window record (O, G and W lines)
    <p>.log                    optional: the launcher's -l file (timer overruns, fail reason);
                               in a run under the starvation load it also holds cpu-load's
                               `start … startNs` and `end … endNs` lines (with -l the children's
                               output goes there; without it, to status-lines.txt, the
                               launcher's standard output, which is read as well)
    <p>.flood                  a run under the load only: one answer of `faultctl flood` a line
    <p>.evflood                a run under the event-request flood only: the start and end lines
                               of every fixtures/event_flood.cpp the series started (both forms:
                               with no argument, and with ` asked <rate|max>` and `countBound`)

Verdict of a run:
    VOID     a `free -m` reading before or after it shows swap used above the run's limit or
             less than 1500 MB available. The swap limit is 500 MB unless the run's host.txt
             has a line `swap_limit_mb <n>` (qnx/measure.sh writes the limit the series was
             started with, by default 1000 since Dec 14; 500 stays the reading of an old
             record without that line); the limit of every run is printed. Listed, in no figure.
    REFUSED  the step log is INCOMPLETE or the records do not agree: the force sample numbers
             of .times, .meas and the M lines that say `run`; the command inputs of the log
             and the windows the classifiers sent and had answered `run`; the `c` lines of
             .meas and the command inputs of the log (as many, the same seq on a command, a
             rejected input never `admitted`, a command never anything but `admitted` or
             `not checked`). Listed, in no figure. Nothing is repaired.
             A run under the load also when an answer to `faultctl flood` is not `accepted`,
             a load's start line has no end line, or there are not as many loads as the run's
             host.txt says (`loads <n>`).
             A run under the event-request flood also when a flood's start line has no end
             line, there are not as many floods as host.txt says (`floods <n>`), a flood says
             `other` above 0, or the number of `REFUSED launcher request from pid <p>` lines in
             <p>.log differs from what the flood of that pid says it had refused (`eperm`). A
             run with both a starvation load and an event-request flood.
    VALID    otherwise. A run the supervisor Failed is VALID, kept in every figure and marked.

Quantities, all from stamps of the target's CLOCK_MONOTONIC, in microseconds:
    1   force age: the ageUs the wrapper computed for every force input
    2a  force cadence at the source: timestampNs of consecutive samples of hand-sim
    2b  force cadence at the supervisor: its stamps of consecutive force inputs of one run
    3a  command gap, windows of consecutive hops: the supervisor's stamps of consecutive
        command inputs of one run and one classifier
    3b  command gap across a dropped window (a G line between the two windows)
    3x  command gap of any other kind (a flat window or an unlogged command between); only
        shown when there is one
    3c  window age at the send: the W lines' ageUs
    4a  command-to-application delay: from the supervisor's stamp of a command handled as
        input number g of its run to the moment hand-sim holds an accepted reply of the same
        run with generation >= g. The plant step that uses it comes one period later.
    4b  the same, only for commands whose record shows a changed target
    5a  tick lateness, spacing: spacing of consecutive ticks of one run minus the tick period
    5b  tick lateness, grid: each tick's stamp minus a grid of one tick period laid from the
        run's first tick (also contains any drift between timer and clock)
For each: count, smallest, median, 99th and 99.9th percentile (nearest rank), largest, per
run and over all valid runs. No sample is removed.

Only when a run's .meas has `c` lines (what the supervisor's run control recorded when it
checked the receipt a command cited; supervisor/run_control.h, Effects):
    3e  receipt age at admission: the age of the cited window as the admission rule computed
        it, for every admitted command. Beside it a count table of the answers to every
        command input (msg::Admission) with the ages of the commands answered Expired.
    3f  receipts behind at admission: how many registrations were stored after the cited one,
        as a count table (0, 1, 2, ...) over the admitted commands, with the largest among the
        commands whose receipt was found and that were not admitted, and the number of
        commands answered `receipt unknown`.
Under a load or flood both go to the three classes by the supervisor's stamp of the command,
and a table per load says how many commands answered Expired are stamped in it or in the
1000 ms after it, with their ages, and how the first command after its end was answered.

A run under the starvation load (qnx/measure.sh load) is one whose host.txt has a `loads` line,
whose launcher log or status-lines.txt has a cpu-load line or which has a .flood file. Its load windows are the
load's own startNs and endNs, on the same clock as every stamp above. Each sample of 1, 2a,
2b, 3c, 4a, 4b, 5a and 5b then goes to one of three classes by the stamp that ends its
interval, and each quantity gets one table per class:
    in a load       from a load's startNs to its endNs, both included
    after a load    the 1000 ms after an endNs
    between loads   every other time of the run
The ending stamp: 1 and 2b the supervisor's stamp of the force input; 2a the later sample's
timestampNs; 3c the supervisor's stamp of the window's command (a sent window with no command
input in the log has no stamp on this clock: it is counted per run and is in no class); 4a and
4b hand-sim's replyNs; 5a the later tick; 5b the tick. Command gaps: 3a, 3b and 3x hold only
gaps that touch no load; a gap with a load window between or around its two commands, or one
of its commands inside a load, is
    3d  command gap across a load
and is in no other row. Also per load: the commands, force samples and ticks stamped in it,
its largest force age, and the last command at or before its end and the first after it. A
run without load windows gives the report it gave before there were any.

A run under the event-request flood (qnx/measure.sh events) is one whose host.txt has a
`floods` line or which has an .evflood file. Its windows are each flooder's own startNs and
endNs; the classes are "in a flood", "after a flood" and "between floods", everything else as
under the load (3d: command gap across a flood). It also gets table F, per run and class:
    floods, requests sent, requests refused (the flooders' own counts, all "in a flood"),
    periods a flooder came late to; REFUSED lines in the supervisor's log; changes of mode out
    of ACTIVE in the supervisor's log; `@events` lines, their entries of kind Refused and of
    other kinds, `lost` ranges and the entries in them (a range across a run change is counted
    as a range, its entries are not known); `@status` lines and the growth of their `held`;
    the launcher's lines `event request FAILED` and `status request FAILED`
and per run: the supervisor's closing counts (timer overruns, refused messages, event requests
throttled), the last `held`, the bytes of <p>.log and of status-lines.txt.
The class of a supervisor line is its own stamp. The class of a launcher line (`@status`,
`@events`, the launcher's log lines) is its own `ms` since the launcher's start, with the
launcher's start taken as the supervisor's start minus the `ms` of the launcher's line `spawn
supervisor` (0 without one): good to the few milliseconds a supervisor needs to start. An
`@events` line is classed by when the launcher wrote it, not by when its entries were made.

Prints the tables as text and writes <series dir>/report.md with the same tables as Markdown.
Exit status: 0 when at least one run is VALID (with --verdict: when the run is VALID), else 1;
2 on a usage error. The numbers are whatever clock the target had: for the QEMU guest, guest
times on a laptop, never hardware figures. This tool chooses no limit.
"""
import bisect
import json
import math
import re
import sys
from pathlib import Path

SWAP_USED_MAX_MB = 500
AVAILABLE_MIN_MB = 1500
FIELDS = 28
TICK, COMMAND, REJECTED, FORCE = 0, 1, 2, 3
TARGET_FIELD = 12
EVENT_FIELD = 27
EVENT_TARGET_CHANGED = 6
LABEL = "QEMU guest times on a laptop"

QUANTITIES = [
    ("force_age", "1 Force age (the wrapper's ageUs of every force input)"),
    ("cadence_source", "2a Force cadence at the source (hand-sim's timestamps)"),
    ("cadence_supervisor", "2b Force cadence at the supervisor (its stamps)"),
    ("gap_consecutive", "3a Command gap, windows of consecutive hops"),
    ("gap_dropped", "3b Command gap across a dropped window (join, wrap, overrun)"),
    ("gap_other", "3x Command gap of any other kind"),
    ("window_age", "3c Window age at the send (classifier's ageUs)"),
    ("delay_all", "4a Command-to-application delay, every command"),
    ("delay_changed", "4b Command-to-application delay, commands that changed the target"),
    ("tick_spacing", "5a Tick lateness: spacing minus the tick period"),
    ("tick_grid", "5b Tick lateness: stamp minus a grid from the run's first tick"),
]
OPTIONAL = {"gap_other"}
CLASSIFIED = ("force_age", "cadence_source", "cadence_supervisor", "window_age", "delay_all",
              "delay_changed", "tick_spacing", "tick_grid")
AFTER_NS = 1_000_000_000
CLASSES = [("in", "in a load"), ("after", "after a load (the 1000 ms after its end)"),
           ("between", "between loads")]
GAP_LOAD = ("gap_load", "3d Command gap across a load")
RECEIPT_AGE = "3e Receipt age at admission (admitted commands; the age the supervisor's admission rule computed)"
# msg::Admission (common/messages.h), by number.
ADMISSIONS = ["not checked", "admitted", "no receipt cited", "receipt unknown", "receipt already used",
              "receipt expired", "window stamped in the future", "window not later than the last cited"]
ADMITTED, UNKNOWN, EXPIRED = 1, 3, 5
FOUND = (1, 4, 5, 6, 7)   # the answers that mean the cited receipt was in the registry
AGES_LISTED = 12
FLOOD_CLASSES = [("in", "in a flood"), ("after", "after a flood (the 1000 ms after its end)"),
                 ("between", "between floods")]
KIND_REFUSED = 5    # msg::EventKind::Refused (common/messages.h)
FLOOD_COUNTS = ["floods", "requests sent", "requests refused", "late periods", "REFUSED lines in the log",
                "changes out of ACTIVE", "@events lines", "entries Refused", "entries of other kinds",
                "lost ranges", "entries in lost ranges", "lost ranges across a run change", "@status lines",
                "growth of held", "event request FAILED", "status request FAILED"]


def classes_of(kind):
    """The three classes with their texts for a run under the load or under the flood."""
    return FLOOD_CLASSES if kind == "flood" else CLASSES


class Refused(Exception):
    """The run's records cannot be used as they are."""


def percentile(values, q):
    """Nearest-rank percentile of a non-empty list."""
    ordered = sorted(values)
    # Rounded first: 99.9 / 100 * 1000 is a hair above 999 in floating point.
    return ordered[max(0, math.ceil(round(q * len(ordered) / 100, 9)) - 1)]


def stats(values):
    """[count, smallest, median, 99th, 99.9th, largest]; the five are None for no values."""
    if not values:
        return [0, None, None, None, None, None]
    return [len(values), min(values), percentile(values, 50), percentile(values, 99),
            percentile(values, 99.9), max(values)]


def fmt(value):
    if value is None:
        return "-"
    if isinstance(value, float):
        return f"{value:.1f}"
    return str(value)


# ---------------------------------------------------------------------------------------
# The host's memory readings

def read_host(run_dir):
    """host.txt as {key: text}; the four free lines under 'before Mem:' and so on."""
    out = {}
    path = Path(run_dir) / "host.txt"
    if not path.is_file():
        return out
    for line in path.read_text().splitlines():
        m = re.match(r"(before|after) (Mem:|Swap:)\s*(.*)", line)
        if m:
            out[f"{m.group(1)} {m.group(2)}"] = m.group(3)
        elif " " in line:
            key, _, rest = line.partition(" ")
            out.setdefault(key, rest)
    return out


def swap_limit(host):
    """The run's void limit for swap used, MB: its own `swap_limit_mb` line, else the default.
    None when the line is there and is not a whole number."""
    text = host.get("swap_limit_mb")
    if text is None:
        return SWAP_USED_MAX_MB
    return int(text) if text.strip().isdigit() else None


def memory_verdict(host):
    """(ok, text): the void rule on the four kept `free -m` lines."""
    reasons = []
    limit = swap_limit(host)
    if limit is None:
        return (False, f"swap limit not understood: {host['swap_limit_mb']!r}")
    for when in ("before", "after"):
        mem, swap = host.get(f"{when} Mem:"), host.get(f"{when} Swap:")
        if mem is None or swap is None:
            reasons.append(f"no `free -m` reading {when} the run")
            continue
        try:
            available = int(mem.split()[5])
            swap_used = int(swap.split()[1])
        except (IndexError, ValueError):
            reasons.append(f"`free -m` reading {when} the run not understood")
            continue
        if swap_used > limit:
            reasons.append(f"swap used {swap_used} MB {when} the run (limit {limit})")
        if available < AVAILABLE_MIN_MB:
            reasons.append(f"available {available} MB {when} the run (at least {AVAILABLE_MIN_MB} wanted)")
    return (not reasons, "; ".join(reasons))


# ---------------------------------------------------------------------------------------
# One run's records

def find_prefix(run_dir):
    traces = sorted(Path(run_dir).glob("*.trace"))
    if len(traces) != 1:
        raise Refused(f"{len(traces)} step logs (*.trace) in the run directory, expected one")
    return traces[0].with_suffix("")


def read_lines(path):
    try:
        return Path(path).read_text().splitlines()
    except OSError as e:
        raise Refused(f"{Path(path).name}: {e.strerror}") from e


def read_log(prefix):
    """[[record, ...] per supervisor run]; record = (kind, fields, us, sampleSeq, g)."""
    trace, times = read_lines(f"{prefix}.trace"), read_lines(f"{prefix}.times")
    if "INCOMPLETE" in trace or "INCOMPLETE" in times:
        raise Refused("the step log is INCOMPLETE")
    if len(trace) != len(times):
        raise Refused(f"trace has {len(trace)} lines, times has {len(times)}")
    runs = []
    for n, (t, at) in enumerate(zip(trace, times), 1):
        if t == "R" or at == "R":
            if t != at:
                raise Refused(f"log line {n}: run start in only one of trace and times")
            runs.append([])
            continue
        f, when = t.split(), at.split()
        if len(f) != FIELDS or len(when) != 2 or not when[0].isdigit():
            raise Refused(f"log line {n}: not a step log line")
        if not runs:
            raise Refused(f"log line {n}: input before the first run start")
        run = runs[-1]
        us = int(when[0])
        if run and us < run[-1][2]:
            raise Refused(f"log line {n}: time goes backwards")
        run.append((int(f[0]), f, us, int(when[1]), len(run) + 1))
    return runs


def read_meas_all(prefix):
    """(start ns, [(sampleSeq, ageUs)], [(seq, admission, ageUs, behind)]) or Refused."""
    lines = read_lines(f"{prefix}.meas")
    if not lines or not re.fullmatch(r"start \d+", lines[0]):
        raise Refused(".meas: no `start <ns>` line")
    ages, commands = [], []
    for n, line in enumerate(lines[1:], 2):
        f = line.split()
        if f and f[0] == "c":
            if len(f) != 5 or not all(x.isdigit() for x in f[1:]) or int(f[2]) >= len(ADMISSIONS):
                raise Refused(f".meas line {n}: not `c <seq> <admission> <ageUs> <behind>`")
            commands.append(tuple(int(x) for x in f[1:]))
            continue
        if len(f) != 2 or not all(x.isdigit() for x in f):
            raise Refused(f".meas line {n}: not `<sampleSeq> <ageUs>`")
        ages.append((int(f[0]), int(f[1])))
    return int(lines[0].split()[1]), ages, commands


def read_meas(prefix):
    start_ns, ages, _ = read_meas_all(prefix)
    return start_ns, ages


def read_exchanges(prefix):
    """hand-sim's M lines: [(seq, timestampNs, replyNs, outcome, runId, generation)]."""
    out = []
    for n, line in enumerate(read_lines(f"{prefix}.force.1.meas"), 1):
        f = line.split()
        if len(f) != 7 or f[0] != "M" or not all(x.isdigit() for x in f[1:4] + f[5:]):
            raise Refused(f".force.1.meas line {n}: not an M line")
        seq = int(f[1])
        if out and seq != out[-1][0] + 1:
            raise Refused(f".force.1.meas line {n}: sample {seq} after sample {out[-1][0]}")
        out.append((seq, int(f[2]), int(f[3]), f[4], int(f[5]), int(f[6])))
    return out


class Producer:
    """One classifier's two records."""

    def __init__(self, number, sent_lines, window_lines):
        self.number = number
        self.answered_run = []   # seqs answered `run`, in order
        self.pending = None      # a last send without an answer
        self.windows = {}        # seq -> (order of the W line, lastHop, class of the gap before it)
        self.ages = []           # ageUs of every sent window, in the order of self.windows
        self.dropped = 0
        sends = []
        for n, line in enumerate(sent_lines, 1):
            f = line.split()
            if len(f) >= 2 and f[0] == "S" and f[1].isdigit():
                if self.pending is not None:
                    raise Refused(f"producer {number} .sent line {n}: a send before the answer to the last")
                self.pending = int(f[1])
                sends.append(self.pending)
            elif len(f) >= 3 and f[0] == "A" and f[1].isdigit():
                if self.pending != int(f[1]):
                    raise Refused(f"producer {number} .sent line {n}: answer without its send")
                self.pending = None
                if f[2] == "run":
                    self.answered_run.append(int(f[1]))
            else:
                raise Refused(f"producer {number} .sent line {n}: not an S or A line")
        between = "consecutive"
        order = 0
        for n, line in enumerate(window_lines, 1):
            f = line.split()
            if f and f[0] == "G":
                self.dropped += 1
                between = "dropped"
            elif f and f[0] == "W" and len(f) == 12:
                if f[6] != "sent":
                    if between != "dropped":
                        between = "other"
                    continue
                if not (f[2].isdigit() and f[9].isdigit() and f[10].isdigit()):
                    raise Refused(f"producer {number} .windows line {n}: not a W line")
                order += 1
                self.windows[int(f[9])] = (order, int(f[2]), between)
                self.ages.append(int(f[10]))
                between = "consecutive"
            elif f and f[0] == "O":
                continue
            else:
                raise Refused(f"producer {number} .windows line {n}: not an O, G or W line")
        sent_windows = list(self.windows)   # in the order of the file
        # The W line is written before the send: the last window may have no send line.
        if sent_windows != sends and sent_windows[:-1] != sends:
            raise Refused(f"producer {number}: {len(sent_windows)} sent windows in .windows, "
                          f"{len(sends)} sends in .sent, or other numbers")

    def gap_class(self, seq_a, seq_b):
        """The class of the gap between two logged commands of this classifier."""
        a, b = self.windows[seq_a], self.windows[seq_b]
        if b[0] != a[0] + 1:
            return "other"       # a window between them was sent and not logged
        if b[2] == "consecutive" and b[1] != a[1] + 1:
            return "other"
        return b[2]


def read_producers(prefix):
    out = []
    base = Path(str(prefix) + ".producer")
    numbers = sorted(int(p.name.split(".")[-2]) for p in base.parent.glob(base.name + ".*.sent"))
    for number in numbers:
        out.append(Producer(number, read_lines(f"{prefix}.producer.{number}.sent"),
                            read_lines(f"{prefix}.producer.{number}.windows")))
    return out


def match_commands(runs, producers):
    """{(run index, g): (producer, seq)} for every command input, or Refused."""
    commands = [(r, rec) for r, run in enumerate(runs) for rec in run if rec[0] in (COMMAND, REJECTED)]
    owner = {}
    at = 0

    def claim(producer, seq, must):
        nonlocal at
        if at >= len(commands):
            if must:
                raise Refused(f"producer {producer.number} had command {seq} answered `run`; the log has "
                              f"only {len(commands)} command inputs")
            return
        r, rec = commands[at]
        if rec[0] == COMMAND and int(rec[1][1]) != seq:
            if must:
                raise Refused(f"command input {at + 1} of the log has seq {rec[1][1]}; producer "
                              f"{producer.number}'s record says {seq}")
            return
        if not must and rec[0] != COMMAND:
            return
        owner[(r, rec[4])] = (producer, seq)
        at += 1

    for producer in producers:
        for seq in producer.answered_run:
            claim(producer, seq, True)
        if producer.pending is not None:
            claim(producer, producer.pending, False)   # an unanswered last send may be in the log
    if at != len(commands):
        raise Refused(f"the log has {len(commands)} command inputs; the classifiers' records account for {at}")
    return owner


class Loads:
    """The load windows of one run, [(startNs, endNs)] in order, on the target's CLOCK_MONOTONIC."""

    def __init__(self, windows, kind="load", floods=None):
        self.windows = windows
        self.kind = kind             # "load": cpu-load windows; "flood": event_flood windows
        self.floods = floods or []   # per flood, in the order of the windows: its end line's numbers
        self.starts = [s for s, _ in windows]

    def index(self, ns):
        """The number of the load a stamp is in, or None."""
        i = bisect.bisect_right(self.starts, ns) - 1
        return i if i >= 0 and ns <= self.windows[i][1] else None

    def cls(self, ns):
        i = bisect.bisect_right(self.starts, ns) - 1
        if i < 0:
            return "between"
        end = self.windows[i][1]
        return "in" if ns <= end else "after" if ns <= end + AFTER_NS else "between"

    def touches(self, a_ns, b_ns):
        """Whether the time from a to b has any part of a load in it."""
        return any(s <= b_ns and e >= a_ns for s, e in self.windows)


# Both forms of the flooder's lines: without an argument, and with one (` asked <rate|max>` at
# the end of the start line, ` asked <rate|max> countBound <0|1>` at the end of the end line).
FLOOD_START = re.compile(r"event-flood start pid (\d+) policy \S+ priority \d+ runmask 0x[0-9a-f]+ startNs (\d+)"
                         r"( TEST: no clock bound)?(?: asked (\d+|max))?")
FLOOD_END = re.compile(r"event-flood end pid (\d+) elapsedMs (\d+) sent (\d+) eperm (\d+) other (\d+) latePeriods (\d+) endNs (\d+)"
                       r"(?: asked (\d+|max) countBound ([01]))?")
FLOOD_STOPPED = re.compile(r"event-flood stopped pid (\d+) ")
MARKED = ("changes out of ACTIVE", "lost ranges", "entries in lost ranges", "lost ranges across a run change",
          "growth of held", "event request FAILED", "status request FAILED")


def flood_endings(run_dir):
    """How every flooder of a run ended, from its .evflood lines alone and with no rule applied
    (for a run that is REFUSED as well): [{pid, asked, how, sent, elapsed_ms}], `how` one of
    "clock" (an end line, countBound 0 or none), "count" (countBound 1), "stopped" (an answer
    other than EPERM) and "timer" (a start line and nothing after it: the flooder's own timer,
    or whatever else ended it without a line)."""
    out, open_at = [], {}
    for path in sorted(Path(run_dir).glob("*.evflood")):
        for line in path.read_text(errors="replace").splitlines():
            start, end = FLOOD_START.fullmatch(line.strip()), FLOOD_END.fullmatch(line.strip())
            stopped = FLOOD_STOPPED.match(line.strip())
            if start:
                out.append({"pid": start.group(1), "asked": start.group(4), "how": "timer", "sent": None,
                            "elapsed_ms": None})
                open_at[start.group(1)] = out[-1]
            elif end and end.group(1) in open_at:
                entry = open_at.pop(end.group(1))
                entry.update(how="count" if end.group(9) == "1" else "clock", sent=int(end.group(3)),
                             elapsed_ms=int(end.group(2)))
            elif stopped and stopped.group(1) in open_at:
                open_at.pop(stopped.group(1))["how"] = "stopped"
    return out
REFUSED_LINE = re.compile(r"REFUSED launcher request from pid (\d+):")


def read_floods(run_dir, host, log_text):
    """Loads (kind "flood") of a run under the event-request flood, or Refused."""
    floods = []
    for path in sorted(Path(run_dir).glob("*.evflood")):
        pending = None
        for n, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
            start, end = FLOOD_START.fullmatch(line.strip()), FLOOD_END.fullmatch(line.strip())
            if pending is not None and (end is None or end.group(1) != pending[0]):
                raise Refused(f"the start line of flood pid {pending[0]} has no end line")
            if start:
                pending = (start.group(1), int(start.group(2)), start.group(4))
            elif end and pending is not None:
                pid, elapsed, sent, eperm, other, late, end_ns, asked, count_bound = end.groups()
                if asked != pending[2]:
                    raise Refused(f"flood pid {pid}: the start line says asked {pending[2]}, the end line {asked}")
                floods.append({"pid": pid, "start": pending[1], "end": int(end_ns), "sent": int(sent),
                               "eperm": int(eperm), "other": int(other), "late": int(late),
                               "asked": asked, "count_bound": count_bound == "1", "elapsed_ms": int(elapsed)})
                pending = None
            elif end:
                raise Refused(f"an end line of flood pid {end.group(1)} without its start line")
            else:
                raise Refused(f"{path.name} line {n}: not a line of event_flood: {line.strip()[:60]!r}")
        if pending is not None:
            raise Refused(f"the start line of flood pid {pending[0]} has no end line")
    floods.sort(key=lambda f: f["start"])
    wanted = host.get("floods")
    if wanted is not None:
        if not wanted.strip().isdigit():
            raise Refused(f"host.txt: floods {wanted!r} not understood")
        if len(floods) != int(wanted):
            raise Refused(f"{len(floods)} flood windows, {int(wanted)} floods wanted")
    for a, b in zip(floods, floods[1:]):
        if b["start"] <= a["end"]:
            raise Refused("two flood windows overlap")
    said, logged = {}, {}
    for f in floods:
        if f["end"] < f["start"]:
            raise Refused("a flood window ends before it starts")
        if f["other"] > 0:
            raise Refused(f"flood pid {f['pid']}: {f['other']} request(s) answered with something other than EPERM")
        said[f["pid"]] = said.get(f["pid"], 0) + f["eperm"]
    for line in log_text.splitlines():
        if "REFUSED launcher request from pid " in line:
            m = REFUSED_LINE.search(line)
            if m:
                logged[m.group(1)] = logged.get(m.group(1), 0) + 1
    for pid, count in said.items():
        if logged.get(pid, 0) != count:
            raise Refused(f"flood pid {pid} had {count} requests refused; the supervisor's log has "
                          f"{logged.get(pid, 0)} REFUSED lines for it")
    return Loads([(f["start"], f["end"]) for f in floods], "flood", floods)


def read_loads(run_dir, host, prefix, log_text=None):
    """Loads of a run under the starvation load or under the event-request flood (its `kind`
    says which), None for any other run, or Refused. `log_text`: <prefix>.log when the caller
    has read it already."""
    run_dir = Path(run_dir)
    wanted = host.get("loads")
    if log_text is None:
        log = Path(f"{prefix}.log")
        log_text = log.read_text(errors="replace") if log.is_file() else None
    flooded = host.get("floods") is not None or any(run_dir.glob("*.evflood"))
    if flooded:
        if wanted is not None or any(run_dir.glob("*.flood")) or "cpu-load   " in (log_text or ""):
            raise Refused("both a starvation load and an event-request flood in one run")
        return read_floods(run_dir, host, log_text or "")
    status = run_dir / "status-lines.txt"
    text = "".join(t + "\n" for t in (log_text, status.read_text(errors="replace") if status.is_file() else None)
                   if t is not None)
    starts = re.findall(r"^cpu-load   start pid (\d+) .*startNs (\d+)\s*$", text, re.M)
    ends = re.findall(r"^cpu-load   end pid (\d+) .*endNs (\d+)\s*$", text, re.M)
    mentions = len(re.findall(r"cpu-load   (?:start|end) ", text))
    floods = sorted(run_dir.glob("*.flood"))
    if wanted is None and not mentions and not floods:
        return None
    for path in floods:
        for n, answer in enumerate(path.read_text(errors="replace").splitlines(), 1):
            if answer.strip() != "accepted":
                raise Refused(f"{path.name} line {n}: the answer to `faultctl flood` is {answer.strip()!r}, not `accepted`")
    if mentions != len(starts) + len(ends):
        raise Refused("a cpu-load line that is not whole")
    end_of = {}
    for pid, ns in ends:
        if pid in end_of:
            raise Refused(f"two end lines of load pid {pid}")
        end_of[pid] = int(ns)
    windows = []
    for pid, ns in starts:
        if pid not in end_of:
            raise Refused(f"the start line of load pid {pid} has no end line")
        windows.append((int(ns), end_of.pop(pid)))
    if end_of:
        raise Refused(f"an end line of load pid {sorted(end_of)[0]} without its start line")
    windows.sort()
    for (_, e), (s, _) in zip(windows, windows[1:]):
        if s <= e:
            raise Refused("two load windows overlap")
    if any(e < s for s, e in windows):
        raise Refused("a load window ends before it starts")
    answers = sum(len(path.read_text(errors="replace").splitlines()) for path in floods)
    if floods and answers != len(windows):
        raise Refused(f"{answers} accepted answers to `faultctl flood`, {len(windows)} load windows")
    if wanted is not None:
        if not wanted.strip().isdigit():
            raise Refused(f"host.txt: loads {wanted!r} not understood")
        if len(windows) != int(wanted):
            raise Refused(f"{len(windows)} load windows, {int(wanted)} loads wanted")
    return Loads(windows)


class Run:
    """The quantities of one valid run."""

    def __init__(self):
        self.values = {key: [] for key, _ in QUANTITIES}
        self.values[GAP_LOAD[0]] = []
        self.facts = {}
        self.failed = None   # the reason when the supervisor Failed a run
        self.loads = None    # Loads of a run under the starvation load
        self.by_class = {key: {c: [] for c, _ in CLASSES} for key in CLASSIFIED}
        self.per_load = []   # one row of facts per load
        self.flood = None    # table F of a run under the event-request flood: {class: {count: n}}
        self.flood_run = {}  # table F, the per-run part
        # For tests/flood_ladder.py, a run with windows only; nothing here is in any table of this tool.
        self.stamped = {key: [] for key in CLASSIFIED}   # (ending stamp ns, value) of every classed sample
        self.marks = []      # (ns, name of a table F count in MARKED, amount), in the order read
        self.start_ns = None  # the supervisor's start on the target's clock
        # Only from a .meas with `c` lines: (stamp ns, class or None, seq, admission, ageUs, behind)
        # of every command input, in the order of the log; and one row of facts per load.
        self.receipts = None
        self.receipt_per_load = []
        self.fail_ns = None   # the stamp of the supervisor's first `RUN <n> FAILED` line

    def add(self, key, end_ns, value):
        """One sample, with the stamp (ns, target clock) that ends its interval."""
        self.values[key].append(value)
        if self.loads is not None:
            self.by_class[key][self.loads.cls(end_ns)].append(value)
            self.stamped[key].append((end_ns, value))


def load_run(run_dir, tick_us, host=None):
    """A Run, or Refused."""
    prefix = find_prefix(run_dir)
    runs = read_log(prefix)
    start_ns, ages, c_lines = read_meas_all(prefix)
    exchanges = read_exchanges(prefix)
    producers = read_producers(prefix)
    out = Run()
    out.start_ns = start_ns
    log = Path(f"{prefix}.log")
    text = log.read_text(errors="replace") if log.is_file() else ""
    out.loads = read_loads(run_dir, read_host(run_dir) if host is None else host, prefix,
                           text if log.is_file() else None)
    noun = out.loads.kind if out.loads is not None else "load"
    v = out.values

    def at(us):
        """A stamp of the supervisor on the target's clock, ns."""
        return start_ns + us * 1000

    # Force samples: .times, .meas and hand-sim's `run` answers name the same samples.
    logged = [rec[3] for run in runs for rec in run if rec[0] == FORCE]
    if logged != [seq for seq, _ in ages]:
        raise Refused(f"force samples: .times has {len(logged)}, .meas has {len(ages)}, or other numbers")
    said_run = [e[0] for e in exchanges if e[3].startswith("run")]
    # hand-sim writes its line after the reply: the last logged sample may have none.
    if said_run != logged and said_run != logged[:-1]:
        raise Refused(f"force samples: the log has {len(logged)}, hand-sim's M lines say `run` for "
                      f"{len(said_run)}, or other numbers")
    owner = match_commands(runs, producers)

    force_us = [rec[2] for run in runs for rec in run if rec[0] == FORCE]
    for (_, age), us in zip(ages, force_us):
        out.add("force_age", at(us), age)
    for a, b in zip(exchanges, exchanges[1:]):
        out.add("cadence_source", b[1], (b[1] - a[1]) / 1000)
    stamp_of = {(id(p), seq): at(run[g - 1][2]) for (r, g), (p, seq) in owner.items() for run in [runs[r]]}
    unstamped = 0
    for p in producers:
        for seq, age in zip(p.windows, p.ages):
            ns = stamp_of.get((id(p), seq))
            if ns is None and out.loads is not None:
                unstamped += 1       # sent, no command input in the log: no stamp on this clock
                v["window_age"].append(age)
            else:
                out.add("window_age", ns, age)

    by_seq = {e[0]: e for e in exchanges}
    unseen = 0
    for r, run in enumerate(runs):
        force = [rec for rec in run if rec[0] == FORCE]
        for a, b in zip(force, force[1:]):
            out.add("cadence_supervisor", at(b[2]), b[2] - a[2])
        ticks = [rec[2] for rec in run if rec[0] == TICK]
        for k, (a, b) in enumerate(zip(ticks, ticks[1:]), 1):
            out.add("tick_spacing", at(b), b - a - tick_us)
            out.add("tick_grid", at(b), b - ticks[0] - k * tick_us)

        # The run's id is the one hand-sim was told for the sample that started the run.
        first = by_seq.get(run[0][3]) if run and run[0][0] == FORCE else None
        run_id = first[4] if first else None
        held = [(e[5], e[2]) for e in exchanges
                if e[4] == run_id and e[3] in ("run", "waiting", "failed")]
        generations = [g for g, _ in held]
        if generations != sorted(generations):
            raise Refused(f"run {run_id}: hand-sim's accepted generations go backwards")

        last = None        # (producer, seq, us) of the previous command input of this run
        target = None
        for rec in run:
            kind, f, us, _, g = rec
            changed = target is not None and f[TARGET_FIELD] != target
            target = f[TARGET_FIELD]
            if kind not in (COMMAND, REJECTED):
                continue
            producer, seq = owner[(r, g)]
            if last is not None and last[0] is producer:
                if out.loads is not None and out.loads.touches(at(last[2]), at(us)):
                    v[GAP_LOAD[0]].append(us - last[2])
                else:
                    v["gap_" + producer.gap_class(last[1], seq)].append(us - last[2])
            last = (producer, seq, us)
            i = bisect.bisect_left(generations, g)
            if i == len(held):
                unseen += 1      # the run or hand-sim ended before the next exchange
                continue
            delay = (held[i][1] - at(us)) / 1000
            out.add("delay_all", held[i][1], delay)
            if changed or int(f[EVENT_FIELD]) == EVENT_TARGET_CHANGED:
                out.add("delay_changed", held[i][1], delay)

    if c_lines:
        inputs_c = [rec for run in runs for rec in run if rec[0] in (COMMAND, REJECTED)]
        if len(inputs_c) != len(c_lines):
            raise Refused(f"commands: the log has {len(inputs_c)} command inputs, .meas has {len(c_lines)} `c` lines")
        out.receipts = []
        for n, (rec, (seq, admission, age, behind)) in enumerate(zip(inputs_c, c_lines), 1):
            if rec[0] == COMMAND and (int(rec[1][1]) != seq or admission not in (0, ADMITTED)):
                raise Refused(f"`c` line {n} of .meas (seq {seq}, {ADMISSIONS[admission]}) does not fit command "
                              f"input {n} of the log (seq {rec[1][1]})")
            if rec[0] == REJECTED and admission == ADMITTED:
                raise Refused(f"`c` line {n} of .meas says admitted; input {n} of the log is a rejected one")
            ns = at(rec[2])
            out.receipts.append((ns, out.loads.cls(ns) if out.loads is not None else None, seq, admission, age, behind))

    m = re.search(r"exit: (\d+) inputs logged.*?, (\d+) timer overruns", text)
    inputs = sum(len(run) for run in runs)
    if m and int(m.group(1)) != inputs:
        raise Refused(f"the supervisor said {m.group(1)} inputs logged; the log has {inputs}")
    reasons = re.findall(r"RUN (\d+) FAILED: ([^.]*)\.", text)
    if reasons:
        out.failed = "; ".join(f"run {n}: {why}" for n, why in reasons)
        m_fail = re.search(r"^supervisor\s+(\d+)\.(\d+) ms  RUN \d+ FAILED: ", text, re.M)
        if m_fail:
            out.fail_ns = start_ns + (int(m_fail.group(1)) * 1000 + int(m_fail.group(2))) * 1000
    elif any(e[3].startswith("failed") for e in exchanges):
        out.failed = "reason not in the log"
    out.facts = {
        "supervisor runs": len(runs),
        "inputs": inputs,
        "force samples": len(logged),
        "ticks": sum(1 for run in runs for rec in run if rec[0] == TICK),
        "commands": len(owner),
        "windows dropped": sum(p.dropped for p in producers),
        "timer overruns": int(m.group(2)) if m else None,
        "commands with no application seen": unseen,
        "largest force age": max(v["force_age"]) if v["force_age"] else None,
        "largest tick spacing": max(v["tick_spacing"]) + tick_us if v["tick_spacing"] else None,
    }
    if out.loads is not None:
        c = out.by_class
        commands = sorted(at(rec[2]) for run in runs for rec in run if rec[0] in (COMMAND, REJECTED))
        tick_ns = [at(rec[2]) for run in runs for rec in run if rec[0] == TICK]
        inside = {"commands": [0] * len(out.loads.windows), "force": [0] * len(out.loads.windows),
                  "ticks": [0] * len(out.loads.windows)}
        age_in = [None] * len(out.loads.windows)
        for name, stamps in (("commands", commands), ("force", [at(us) for us in force_us]), ("ticks", tick_ns)):
            for ns in stamps:
                i = out.loads.index(ns)
                if i is not None:
                    inside[name][i] += 1
        for (_, age), us in zip(ages, force_us):
            i = out.loads.index(at(us))
            if i is not None and (age_in[i] is None or age > age_in[i]):
                age_in[i] = age
        for i, (s, e) in enumerate(out.loads.windows):
            k = bisect.bisect_right(commands, e)
            out.per_load.append([
                i + 1, round((s - start_ns) / 1e6, 1), round((e - s) / 1e6, 1), inside["commands"][i],
                inside["force"][i], inside["ticks"][i], age_in[i],
                round((commands[k - 1] - s) / 1000) if k > 0 else None,
                round((commands[k] - e) / 1000) if k < len(commands) else None])

        if out.receipts is not None:
            for i, (s, e) in enumerate(out.loads.windows):
                expired = [x for x in out.receipts if x[3] == EXPIRED and s <= x[0] <= e + AFTER_NS]
                first = next((x for x in out.receipts if x[0] > e), None)
                out.receipt_per_load.append([
                    i + 1, len(expired), " ".join(str(x[4]) for x in expired) or None,
                    ADMISSIONS[first[3]] if first else None, first[4] if first else None,
                    round((first[0] - e) / 1000) if first else None])

        def largest(key, cls, add=0):
            return max(c[key][cls]) + add if c[key][cls] else None

        out.facts.update({
            f"{noun}s": len(out.loads.windows),
            f"commands in the {noun}s": sum(inside["commands"]),
            f"force samples in the {noun}s": sum(inside["force"]),
            f"ticks in the {noun}s": sum(inside["ticks"]),
            "sent windows with no stamp": unstamped,
        })
        for cls, where in (("in", f"in a {noun}"), ("after", f"after a {noun}"), ("between", f"between {noun}s")):
            out.facts[f"largest force age {where}"] = largest("force_age", cls)
            out.facts[f"largest tick spacing {where}"] = largest("tick_spacing", cls, tick_us)
            if noun == "flood":
                out.facts[f"largest command-to-application delay {where}"] = largest("delay_all", cls)
        if noun == "flood":
            flood_table(out, run_dir, log, text, start_ns)
    return out


SUPERVISOR_LINE = re.compile(r"supervisor\s+(\d+)\.(\d+) ms  (.*)")
LAUNCHER_LINE = re.compile(r"launcher\s+(\d+) ms  (.*)")


def flood_table(out, run_dir, log, log_text, start_ns):
    """Table F of a run under the event-request flood, into out.flood and out.flood_run."""
    counts = {cls: dict.fromkeys(FLOOD_COUNTS, 0) for cls, _ in FLOOD_CLASSES}
    for f in out.loads.floods:
        c = counts["in"]
        c["floods"] += 1
        c["requests sent"] += f["sent"]
        c["requests refused"] += f["eperm"]
        c["late periods"] += f["late"]
    spawn = re.search(r"^launcher\s+(\d+) ms  spawn supervisor pid", log_text, re.M)
    launcher_start = start_ns - (int(spawn.group(1)) if spawn else 0) * 1_000_000

    def launcher_cls(ms):
        return out.loads.cls(launcher_start + ms * 1_000_000)

    def count(ns, name, amount=1):
        counts[out.loads.cls(ns)][name] += amount
        out.marks.append((ns, name, amount))

    def launcher_count(ms, name, amount=1):
        count(launcher_start + ms * 1_000_000, name, amount)

    closing = None
    for line in log_text.splitlines():
        if line.startswith("supervisor "):
            m = SUPERVISOR_LINE.match(line)
            if not m:
                continue
            what = m.group(3)
            ns = start_ns + (int(m.group(1)) * 1000 + int(m.group(2))) * 1000
            if what.startswith("REFUSED "):
                counts[out.loads.cls(ns)]["REFUSED lines in the log"] += 1
            elif what.startswith("ACTIVE ") and "->" in what and not what.split("->")[1].split()[0] == "ACTIVE":
                count(ns, "changes out of ACTIVE")
            elif what.startswith("exit: "):
                closing = re.search(r"(\d+) timer overruns.*?(\d+) refused messages, (\d+) event requests throttled", what)
        elif line.startswith("launcher "):
            m = LAUNCHER_LINE.match(line)
            if m and "event request FAILED" in m.group(2):
                launcher_count(int(m.group(1)), "event request FAILED")
            elif m and "status request FAILED" in m.group(2):
                launcher_count(int(m.group(1)), "status request FAILED")

    status = Path(run_dir) / "status-lines.txt"
    held = last_held = None
    unread = status_bytes = 0
    if status.is_file():
        status_bytes = status.stat().st_size
        with open(status, errors="replace") as lines:
            for line in lines:
                is_status = line.startswith("@status ")
                if not is_status and not line.startswith("@events "):
                    continue
                try:
                    data = json.loads(line[8:])
                    c = counts[launcher_cls(data["ms"])]
                    if is_status:
                        c["@status lines"] += 1
                        last_held = data["held"]
                        if held is not None and last_held > held:
                            launcher_count(data["ms"], "growth of held", last_held - held)
                        held = last_held
                        continue
                    refused = sum(1 for e in data["e"] if e[3] == KIND_REFUSED)
                    lost = data["lost"]
                    c["@events lines"] += 1
                    c["entries Refused"] += refused
                    c["entries of other kinds"] += len(data["e"]) - refused
                    if lost is not None:
                        launcher_count(data["ms"], "lost ranges")
                        if lost[0] == lost[2]:
                            launcher_count(data["ms"], "entries in lost ranges", lost[3] - lost[1] + 1)
                        else:
                            launcher_count(data["ms"], "lost ranges across a run change")
                except (ValueError, KeyError, TypeError, IndexError):
                    unread += 1
    out.flood = counts
    out.flood_run = {
        "timer overruns": int(closing.group(1)) if closing else None,
        "refused messages (supervisor's closing count)": int(closing.group(2)) if closing else None,
        "event requests throttled": int(closing.group(3)) if closing else None,
        "last held": last_held,
        "@ lines not understood": unread,
        "bytes of the log": log.stat().st_size if log.is_file() else None,
        "bytes of status-lines.txt": status_bytes,
    }


def verdict_of(run_dir, tick_us):
    """('VALID' | 'VOID' | 'REFUSED', reason, Run or None, host readings)."""
    host = read_host(run_dir)
    ok, why = memory_verdict(host)
    if not ok:
        return "VOID", why, None, host
    try:
        return "VALID", "", load_run(run_dir, tick_us, host), host
    except Refused as e:
        return "REFUSED", str(e), None, host


# ---------------------------------------------------------------------------------------
# The clock probe

def read_clock(path):
    """(key/value rows, lateness list in ns) of fixtures/clock_probe.cpp's output."""
    rows, late = [], []
    for line in Path(path).read_text().splitlines():
        key, _, value = line.partition(" ")
        if key == "L":
            late.append(int(value))
        elif value:
            rows.append((key, value))
    return rows, late


# ---------------------------------------------------------------------------------------
# Tables

def table_text(title, header, rows):
    widths = [max(len(str(c)) for c in col) for col in zip(header, *rows)] if rows else [len(h) for h in header]
    lines = [title, "  " + "  ".join(str(h).ljust(w) for h, w in zip(header, widths))]
    for row in rows:
        lines.append("  " + "  ".join(str(c).ljust(w) if i == 0 else str(c).rjust(w)
                                      for i, (c, w) in enumerate(zip(row, widths))))
    return "\n".join(lines) + "\n"


def table_md(title, header, rows):
    lines = [f"**{title}**", "", "| " + " | ".join(header) + " |",
             "|" + "|".join(["---"] + ["---:"] * (len(header) - 1)) + "|"]
    lines += ["| " + " | ".join(str(c) for c in row) + " |" for row in rows]
    return "\n".join(lines) + "\n"


STAT_HEADER = ["run", "count", "smallest", "median", "99th", "99.9th", "largest"]


def ages_text(ages):
    ages = sorted(ages)
    if len(ages) <= AGES_LISTED:
        return " ".join(str(a) for a in ages) or "-"
    return f"{len(ages)} ages, {ages[0]} to {ages[-1]}"


def receipt_tables(tables, group, label, total, classes, noun):
    """Tables 3e and 3f for the runs of `group` whose .meas has `c` lines."""
    group = [(name, run) for name, run in group if run.receipts is not None]
    if not group:
        return
    parts = [(cls, text) for cls, text in classes] if classes else [(None, None)]

    def picked(run, cls):
        return [x for x in run.receipts if cls is None or x[1] == cls]

    for cls, text in parts:
        rows = [[label(name, run)] + [fmt(x) for x in stats([x[4] for x in picked(run, cls) if x[3] == ADMITTED])]
                for name, run in group]
        rows.append([total] + [fmt(x) for x in stats([x[4] for _, run in group for x in picked(run, cls)
                                                      if x[3] == ADMITTED])])
        tables.append((f"{RECEIPT_AGE}{'; ' + text if text else ''}. {LABEL}, microseconds", STAT_HEADER, rows))

    lead = ["run"] + (["class"] if classes else [])
    rows = []
    for name, run in group + [(total, None)]:
        for cls, text in parts:
            xs = picked(run, cls) if run is not None else [x for _, r in group for x in picked(r, cls)]
            rows.append([label(name, run) if run is not None else name] + ([text] if classes else [])
                        + [len(xs)] + [sum(1 for x in xs if x[3] == a) for a in range(len(ADMISSIONS))]
                        + [ages_text([x[4] for x in xs if x[3] == EXPIRED])])
    tables.append((f"3e Answers to every command input (the supervisor's admission), and the receipt ages of the "
                   f"commands answered `receipt expired`. {LABEL}; counts, ages in microseconds",
                   lead + ["commands"] + ADMISSIONS + ["ages of the expired"], rows))

    admitted = [x[5] for _, run in group for x in run.receipts if x[3] == ADMITTED]
    top = max(admitted) if admitted else 0
    rows = []
    for name, run in group + [(total, None)]:
        for cls, text in parts:
            xs = picked(run, cls) if run is not None else [x for _, r in group for x in picked(r, cls)]
            own = [x[5] for x in xs if x[3] == ADMITTED]
            others = [x[5] for x in xs if x[3] in FOUND and x[3] != ADMITTED]
            rows.append([label(name, run) if run is not None else name] + ([text] if classes else [])
                        + [len(own)] + [own.count(k) for k in range(top + 1)]
                        + [fmt(max(own) if own else None), fmt(max(others) if others else None),
                           sum(1 for x in xs if x[3] == UNKNOWN)])
    tables.append((f"3f Receipts behind at admission: registrations stored after the cited one. {LABEL}; counts of "
                   "admitted commands per number behind",
                   lead + ["admitted"] + [str(k) for k in range(top + 1)]
                   + ["largest", "largest, receipt found and not admitted", "receipt unknown"], rows))
    if classes:
        rows = [[label(name, run)] + [fmt(x) for x in row] for name, run in group for row in run.receipt_per_load]
        tables.append((f"3e Per {noun}: commands answered `receipt expired` stamped in it or in the 1000 ms after "
                       f"it, and the answer to the first command stamped after its end. {LABEL}; ages in "
                       f"microseconds, the stamp in microseconds from the {noun}'s end",
                       ["run", noun, "expired", "their receipt ages", "first command after its end: answer",
                        "its receipt age", "its stamp"], rows))


def build_tables(entries, clock):
    """[(title, header, rows)] from [(name, verdict, reason, Run or None, host)]."""
    tables = []
    rows = []
    for name, verdict, reason, _, host in entries:
        rows.append([name, host.get("started", "-"), verdict + (f": {reason}" if reason else ""),
                     fmt(swap_limit(host)),
                     host.get("before Mem:", "-"), host.get("before Swap:", "-"),
                     host.get("after Mem:", "-"), host.get("after Swap:", "-")])
    tables.append(("Runs and the host's memory (`free -m`, MB: Mem total used free shared buff/cache "
                   "available; Swap total used free). Void rule: swap used above the run's limit, or less than "
                   f"{AVAILABLE_MIN_MB} MB available, at either reading",
                   ["run", "started (UTC)", "verdict", "swap limit MB", "Mem before", "Swap before", "Mem after", "Swap after"], rows))
    every = [(name, run) for name, verdict, _, run, _ in entries if verdict == "VALID"]
    windowed = [(name, run) for name, run in every if run.loads is not None]
    valid = [(name, run) for name, run in every if run.loads is None]

    def label(name, run):
        return name + (f" (Failed: {run.failed})" if run.failed else "")

    def stat_table(title, group, values, total):
        rows = [[label(name, run)] + [fmt(x) for x in stats(values(run))] for name, run in group]
        rows.append([total] + [fmt(x) for x in stats([x for _, run in group for x in values(run)])])
        tables.append((f"{title}. {LABEL}, microseconds", STAT_HEADER, rows))

    for key, title in QUANTITIES if valid or not windowed else []:
        if key in OPTIONAL and not any(run.values[key] for _, run in valid):
            continue
        stat_table(title, valid, lambda run, key=key: run.values[key], f"all {len(valid)} valid runs")
    receipt_tables(tables, valid, label, f"all {len(valid)} valid runs", None, None)
    if valid:
        keys = list(valid[0][1].facts)
        rows = [[label(name, run)] + [fmt(run.facts[k]) for k in keys] for name, run in valid]
        tables.append((f"Per run. {LABEL}; largest force age and largest tick spacing in microseconds",
                       ["run"] + keys, rows))

    # Runs under the starvation load, then runs under the event-request flood: one table per
    # quantity and class; the command gaps apart.
    for noun in ("load", "flood"):
        loaded = [(name, run) for name, run in windowed if run.loads.kind == noun]
        if not loaded:
            continue
        total = f"all {len(loaded)} valid runs under the {noun}"
        for key, title in QUANTITIES:
            if key in CLASSIFIED:
                for cls, text in classes_of(noun):
                    stat_table(f"{title}; {text}", loaded, lambda run, key=key, cls=cls: run.by_class[key][cls], total)
                continue
            if key in OPTIONAL and not any(run.values[key] for _, run in loaded):
                continue
            stat_table(f"{title}; gaps that touch no {noun}", loaded, lambda run, key=key: run.values[key], total)
            if key == "gap_dropped":
                stat_table(GAP_LOAD[1][:-4] + noun, loaded, lambda run: run.values[GAP_LOAD[0]], total)
        receipt_tables(tables, loaded, label, total, classes_of(noun), noun)
        keys = list(loaded[0][1].facts)
        rows = [[label(name, run)] + [fmt(run.facts[k]) for k in keys] for name, run in loaded]
        tables.append((f"Per run under the {noun}. {LABEL}; force ages{', tick spacings and delays' if noun == 'flood' else ' and tick spacings'} in microseconds; the "
                       "first largest force age and tick spacing are over the whole run",
                       ["run"] + keys, rows))
        rows = [[label(name, run)] + [fmt(x) for x in row] for name, run in loaded for row in run.per_load]
        tables.append((f"Per {noun}. {LABEL}; start in ms after the supervisor's start, length in ms, the rest "
                       f"in microseconds; the last command at or before the {noun}'s end is given from the {noun}'s "
                       f"start, the first command after it from the {noun}'s end",
                       ["run", noun, "start ms", "length ms", "commands in it", "force samples in it",
                        "ticks in it", "largest force age in it", "last command, from its start",
                        "first command, from its end"], rows))
        if noun != "flood":
            continue
        short = {"in": "in a flood", "after": "after a flood", "between": "between floods"}
        rows = []
        for name, run in loaded + [(total, None)]:
            for cls in ("in", "after", "between", "whole run"):
                group = [run] if run is not None else [r for _, r in loaded]
                picked = [r.flood[c] for r in group for c in ((cls,) if cls != "whole run" else tuple(short))]
                rows.append([label(name, run) if run is not None else name, short.get(cls, cls)]
                            + [fmt(sum(c[k] for c in picked)) for k in FLOOD_COUNTS])
        tables.append((f"F Under the event-request flood: requests, log lines, event lines and status lines by class. "
                       f"{LABEL}; counts. A supervisor line is classed by its own stamp, a launcher line by its own "
                       "`ms` (good to a few ms), an `@events` line by when the launcher wrote it",
                       ["run", "class"] + FLOOD_COUNTS, rows))
        keys = list(loaded[0][1].flood_run)
        tables.append((f"F Under the event-request flood: per run. {LABEL}; counts and bytes",
                       ["run"] + keys, [[label(name, run)] + [fmt(run.flood_run[k]) for k in keys] for name, run in loaded]))
    if clock is not None:
        rows, late = clock
        tables.append((f"6 Clock, from clock_probe with no pipeline up. {LABEL}", ["item", "value"],
                       [list(r) for r in rows]))
        tables.append((f"6 Lateness of absolute 10 ms sleeps (clock_probe). {LABEL}, nanoseconds",
                       STAT_HEADER[1:], [[fmt(x) for x in stats(late)]]))
    return tables


def default_tick_ms():
    text = (Path(__file__).resolve().parent.parent / "common" / "params.toml").read_text()
    return int(re.search(r'name = "tickMs"\s*\nvalue = (\d+)', text).group(1))


def run_number(path):
    m = re.fullmatch(r"run(\d+)", path.name)
    return int(m.group(1)) if m else None


def main(argv):
    args = argv[1:]
    tick_ms = None
    if len(args) >= 2 and args[0] == "--tick-ms" and args[1].isdigit() and int(args[1]) > 0:
        tick_ms = int(args[1])
        args = args[2:]
    want_verdict = bool(args) and args[0] == "--verdict"
    if want_verdict:
        args = args[1:]
    if len(args) != 1 or not Path(args[0]).is_dir():
        print("usage: measure_report.py [--tick-ms <n>] <series dir> | --verdict <run dir>", file=sys.stderr)
        return 2
    tick_us = (tick_ms if tick_ms is not None else default_tick_ms()) * 1000
    if want_verdict:
        verdict, reason, _, _ = verdict_of(args[0], tick_us)
        print(verdict + (f": {reason}" if reason else ""))
        return 0 if verdict == "VALID" else 1

    series = Path(args[0])
    dirs = sorted((d for d in series.iterdir() if d.is_dir() and run_number(d) is not None), key=run_number)
    entries = []
    for d in dirs:
        verdict, reason, run, host = verdict_of(d, tick_us)
        entries.append((d.name, verdict, reason, run, host))
    clock_path = series / "clock_probe.txt"
    clock = read_clock(clock_path) if clock_path.is_file() else None
    header = (series / "series.txt").read_text().splitlines() if (series / "series.txt").is_file() else []
    tables = build_tables(entries, clock)

    valid = [e for e in entries if e[1] == "VALID"]
    summary = [f"runs: {len(entries)} attempted, {len(valid)} VALID, "
               f"{sum(1 for e in entries if e[1] == 'VOID')} VOID, "
               f"{sum(1 for e in entries if e[1] == 'REFUSED')} REFUSED. {LABEL}; no limit is chosen here.",
               "void rule: swap used above "
               + " or ".join(str(n) for n in sorted({swap_limit(e[4]) for e in entries} - {None})) +
               f" MB (the limit each run was started with), or less than {AVAILABLE_MIN_MB} MB available, "
               "at either `free -m` reading."]
    for name, verdict, reason, run, _ in entries:
        if verdict != "VALID":
            summary.append(f"  {name}: {verdict}: {reason}")
        elif run.loads is not None:
            noun = run.loads.kind
            summary.append(f"  {name}: {run.facts[noun + 's']} {noun}s; largest force age / largest tick spacing, us: "
                           + "; ".join(f"{text} {fmt(run.facts[f'largest force age {text}'])} / "
                                       f"{fmt(run.facts[f'largest tick spacing {text}'])}"
                                       for text in (f"in a {noun}", f"after a {noun}", f"between {noun}s"))
                           + (f"; Failed: {run.failed}" if run.failed else ""))
            if run.receipts is not None and noun == "load":
                rows = run.receipt_per_load
                odd = [str(row[0]) for row in rows if row[1] != 1]
                let_in = [str(row[0]) for row in rows if row[3] == ADMISSIONS[ADMITTED]]
                summary.append(f"    receipts: {len(rows) - len(odd)} of {len(rows)} {noun}s with exactly one command "
                               f"answered `receipt expired` in or up to 1000 ms after it"
                               + (f" (not: {noun} {', '.join(odd)})" if odd else "")
                               + f"; first command after a {noun} admitted: "
                               + (f"{noun} {', '.join(let_in)}" if let_in else "none"))
            if noun == "flood":
                c = run.flood
                summary.append(f"    requests sent {c['in']['requests sent']}, refused {c['in']['requests refused']}; "
                               "entries in lost ranges "
                               f"{sum(c[k]['entries in lost ranges'] for k in c)}; last held {fmt(run.flood_run['last held'])}")
        else:
            summary.append(f"  {name}: largest force age {fmt(run.facts['largest force age'])} us, largest tick "
                           f"spacing {fmt(run.facts['largest tick spacing'])} us"
                           + (f"; Failed: {run.failed}" if run.failed else ""))

    print("\n".join(header + [""] if header else []) + "\n".join(table_text(*t) for t in tables))
    print("\n".join(summary))
    md = [f"Tick period {tick_us // 1000} ms. Every figure: {LABEL}.", ""]
    md += [line.lstrip("# ") + "  " for line in header] + [""]
    md += [table_md(*t) for t in tables] + summary
    (series / "report.md").write_text("\n".join(md) + "\n")
    return 0 if valid else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
