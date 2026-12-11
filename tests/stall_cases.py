#!/usr/bin/env python3
"""Short disturbances in the records of the measurement series: where, how often, what paused.

    tests/stall_cases.py <measure dir>                 count over every run folder below it
    tests/stall_cases.py --around <run dir> <seconds>  every stream of one run around one moment
    tests/stall_cases.py --host-probe <probe log> <series dir>
                                                       each event of one series against a host probe's log

Reads only what qnx/measure.sh and the starvation series left on disk, through the readers of
tests/measure_report.py and tests/host_gaps.py. Measures and counts; it chooses no limit, names
no cause and changes nothing it reads.

An event (fixed before the data was lined up):
    a tick spacing of the supervisor (two consecutive ticks of one run, the spacing itself, not
    the spacing minus the period) or a cadence of hand-sim's samples (two consecutive
    timestampNs) above 20 ms. Such gaps whose ending stamps are within 500 ms of the one before
    are one event. The event's time is the ending stamp of its first gap.

Class of an event, by its time, and of every second of a run (the exposure):
    first 2 s          the 2 s after the supervisor's start, whatever else runs then
    in a flood / in a load, after a flood / after a load (the 1000 ms after its end),
    between floods / between loads     tests/measure_report.py's classes (Loads.cls)
    unstressed         a run with neither
The load windows of a run of the starvation series are the cpu-load lines of its run.log.
The exposure of a run is the time from its first to its last tick or sample.

Verdict of an event, only where these rules decide; else `not decided`:
    one process    one of the two streams of CPU 0 (the supervisor's ticks at priority 40,
                   hand-sim's samples at 20) has a gap above 20 ms and the other's largest
                   spacing that overlaps this gap is at most 15 ms: it went on.
    one CPU        both have a gap above 20 ms, the two gaps share an interval, hand-sim was
                   not waiting for the supervisor (below), and inside that interval there is a
                   stamp of something that is not timer-driven on CPU 0: a command input or a
                   REFUSED line (the supervisor's stamps of messages from the classifier on
                   CPU 1 and from the flooder), or a line of the launcher (not pinned). Inside:
                   from 10 ms after the interval's start (one tick period: the last stamp before
                   a pause can be that much older than the pause) to 1 ms before its end; for a
                   launcher line, whose stamp is whole milliseconds since a start known to a few
                   ms, 5 ms more at each edge. Such a stamp also says the supervisor's thread
                   itself ran inside the pause of its own ticks.
    whole guest    both have a gap above 20 ms sharing an interval, hand-sim was not waiting
                   for the supervisor, nothing is stamped inside the interval, a window whose
                   command the supervisor stamped between the interval's start and 100 ms after
                   the event's last gap was at least 5 ms old at its send (ageUs, the
                   classifier's own figure: on CPU 1 it came that late to a completed hop, in
                   the same event), and, where the run has host stamps, the telemetry lines'
                   arrival on the host has a gap of at least the interval less 5 ms across it.
                   The word says that both CPUs were late in one event, not that they stopped
                   and started together.
hand-sim takes a sample, sends it to the supervisor and waits for the reply. When the reply to
the last sample before the shared interval came more than 5 ms after the sample's stamp and
inside the interval, hand-sim's pause is not its own: `not decided`.
Nothing on CPU 1 has a stamp of its own (classifier and emg-resmgr write none), and the flooder
and the launcher wait for the supervisor's answers. So a pause of both streams of CPU 0 with
nothing handled inside is `not decided` unless the window age speaks: CPU 0 standing alone and
the whole guest standing leave the same records. A verdict says what paused in the records. It
does not say why.

Per run folder (a directory named run<N>), exactly one of: counted (VALID by
tests/measure_report.py, also when the supervisor Failed the run), VOID, REFUSED, not a run
(neither a step log nor a host.txt). VOID and REFUSED runs are listed and are in no rate.

Also per counted run with host stamps: how far arrival minus tNs (host clock against guest
clock) moved in the run, and how much of that movement lies across the events.

Prints the tables and writes them to <measure dir>/stalls/stalls.txt and stalls.md, anew every
time. Exit status 0 when at least one run was counted, 1 when none, 2 on a usage error. All
times are whatever clock the target had: for the QEMU guest, guest times on a laptop.

--host-probe (rules fixed before the series existed). The probe log is a host-side record made
beside the series, every stamp the host's time.monotonic_ns(), the clock of telemetry.stamps
and stop_host_ns:
    S <ns> <late us>                    the probe's own 2 ms loop woke that long after its last wake
    Q <ns> <wait us> tid <tid> <comm>   a QEMU thread's run-queue wait grew that much in one sample
    P <ns> <pid>                        the probe found the QEMU process (again)
    A <ns>                              the probe was alive (every 10 s)
    M <ns> <majflt> <pswpin> <pswpout>  growth in one second of QEMU's major faults and the host's swap counts
Events, classes and verdicts are the ones above. An event's interval (first gap's start to last
gap's end) becomes host time by the run's own telemetry lines: its start by the arrival of the
last line with tNs at or before it, its end by the arrival of the first line with tNs at or
after it (no run-wide offset: it moves within a run). The event's host window is that interval
widened by 60 ms on each side. An S line covers [ns - late, ns], a Q line [ns - 60 ms, ns].
Host word of an event:
    host late            an S line's cover overlaps the window, no Q line's does
    QEMU thread waited   a Q line's cover overlaps it, no S line's does
    both                 both do
    neither seen         neither does
    no probe record      no line of the probe within 15 s to each side of the window; or no P line
                         before the event; or a P line later than the run's first telemetry line
                         (the process the probe watched is not the one that ran the whole run;
                         the run's files do not hold the pid, so this is what can be checked);
                         or the event cannot be placed (no telemetry line on one side of it)
Per run, over its host interval (first telemetry arrival to stop_host_ns): the S and Q lines,
each put into the class of the guest time its stamp maps to (by the last telemetry line that
arrived before it), and how many of them overlap no event's window. VOID and REFUSED runs are
listed and are in no count. S sees the Linux host's loop standing still, not why; Q sees a wait
for a CPU, not a thread blocked inside the host kernel. Tables are printed and written to
<series dir>/host-probe.txt and host-probe.md, anew every time; exit status as above, 1 also
when the probe log cannot be read.
"""
import bisect
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import host_gaps as hg  # noqa: E402
import measure_report as mr  # noqa: E402

MS = 1_000_000
EVENT_MS = 20           # a spacing above this is an event
MERGE_MS = 500          # gaps ending within this of the one before are one event
FIRST_S = 2             # a run's first seconds are a class of their own
WENT_ON_MS = 15         # the other stream "went on": no spacing above this over the gap
INSIDE_FROM_NS = 10 * MS  # a stamp counts as inside a shared pause from this far after its start
INSIDE_TO_NS = 1 * MS     # ... to this far before its end
LAUNCHER_EXTRA_NS = 5 * MS
WAITING_NS = 5 * MS       # a reply this long after its sample: hand-sim was waiting
AGE_LATE_US = 5000      # a window this old at its send: the classifier came late to it
AGE_AFTER_NS = 100 * MS  # ... if its command was stamped up to this long after the event's last gap
ARRIVAL_SLACK_MS = 5
AROUND_S = 1.0          # --around looks this far to each side
LABEL = "QEMU guest times on a laptop"

FIRST, UNSTRESSED = "first", "unstressed"
CLASS_TEXT = [
    (FIRST, f"first {FIRST_S} s of a run"),
    ("flood in", "in a flood"), ("flood after", "after a flood (1000 ms)"), ("flood between", "between floods"),
    ("load in", "in a load"), ("load after", "after a load (1000 ms)"), ("load between", "between loads"),
    (UNSTRESSED, "unstressed (no flood, no load)"),
]
VERDICTS = ["whole guest", "one CPU", "one process", "not decided"]

HOST_WIDEN_NS = 60 * MS             # an event's host window: its interval and this much on each side
Q_COVER_NS = 60 * MS                # a Q line covers this long up to its stamp
PROBE_NEAR_NS = 15_000_000_000      # no probe line this near the window: no probe record
M_NEAR_NS = 1_000_000_000           # M lines this near the window are shown with the event
HOST_WORDS = ["host late", "QEMU thread waited", "both", "neither seen", "no probe record"]


class Streams:
    """Every stamp of one run, ns on the target's CLOCK_MONOTONIC unless said otherwise."""

    def __init__(self):
        self.start = 0          # the supervisor's start
        self.ticks = []         # [[stamp, ...] per supervisor run]
        self.force = []         # the supervisor's stamps of force inputs
        self.commands = []      # the supervisor's stamps of command inputs
        self.samples = []       # hand-sim's timestampNs
        self.replies = []       # hand-sim's replyNs, one per sample
        self.refused = []       # the supervisor's stamps of its REFUSED lines
        self.launcher = []      # the launcher's own ms stamps, as ns
        self.windows = []       # (the supervisor's stamp of the command, ageUs) of sent windows
        self.telemetry = []     # (arrival on the host ns, tNs)
        self.loads = None       # measure_report.Loads or None
        self.failed = None


def read_streams(run_dir):
    """Streams of a run tests/measure_report.py calls VALID. Raises mr.Refused otherwise."""
    run_dir = Path(run_dir)
    prefix = mr.find_prefix(run_dir)
    runs = mr.read_log(prefix)
    start, _ages = mr.read_meas(prefix)
    exchanges = mr.read_exchanges(prefix)
    producers = mr.read_producers(prefix)
    out = Streams()
    out.start = start

    def at(us):
        return start + us * 1000

    out.ticks = [[at(rec[2]) for rec in run if rec[0] == mr.TICK] for run in runs]
    out.force = [at(rec[2]) for run in runs for rec in run if rec[0] == mr.FORCE]
    out.commands = sorted(at(rec[2]) for run in runs for rec in run if rec[0] in (mr.COMMAND, mr.REJECTED))
    out.samples = [e[1] for e in exchanges]
    out.replies = [e[2] for e in exchanges]
    owner = mr.match_commands(runs, producers)
    stamp_of = {(id(p), seq): at(runs[r][g - 1][2]) for (r, g), (p, seq) in owner.items()}
    for p in producers:
        for seq, age in zip(p.windows, p.ages):
            ns = stamp_of.get((id(p), seq))
            if ns is not None:
                out.windows.append((ns, age))
    out.windows.sort()

    # The launcher's -l file; a run of the starvation series has its lines in run.log instead.
    text = ""
    loads_text = None
    if Path(f"{prefix}.log").is_file():
        text = loads_text = Path(f"{prefix}.log").read_text(errors="replace")
    elif (run_dir / "run.log").is_file():
        # The scenario's own lines quote the cpu-load lines once more: only whole lines count.
        text = (run_dir / "run.log").read_text(errors="replace")
        loads_text = "".join(line + "\n" for line in text.splitlines() if line.startswith("cpu-load   "))
    host = mr.read_host(run_dir)
    out.loads = mr.read_loads(run_dir, host, prefix, loads_text)
    spawn = re.search(r"^launcher\s+(\d+) ms  spawn supervisor pid", text, re.M)
    launcher_start = start - (int(spawn.group(1)) if spawn else 0) * MS
    for line in text.splitlines():
        if line.startswith("supervisor "):
            m = mr.SUPERVISOR_LINE.match(line)
            if m and m.group(3).startswith("REFUSED "):
                out.refused.append(start + (int(m.group(1)) * 1000 + int(m.group(2))) * 1000)
            elif m and " FAILED: " in m.group(3) and out.failed is None:
                out.failed = m.group(3)
        elif line.startswith("launcher "):
            m = mr.LAUNCHER_LINE.match(line)
            if m:
                out.launcher.append(launcher_start + int(m.group(1)) * MS)
    status = run_dir / "status-lines.txt"
    if status.is_file():
        with open(status, errors="replace") as lines:
            for line in lines:
                if line.startswith(("@status ", "@events ")):
                    try:
                        out.launcher.append(launcher_start + int(json.loads(line[8:])["ms"]) * MS)
                    except (ValueError, KeyError, TypeError):
                        pass
    out.refused.sort()
    out.launcher.sort()
    try:
        out.telemetry = [(ns, t_ns) for ns, _, _, t_ns in hg.read_telemetry(run_dir)]
    except hg.NotChecked:
        out.telemetry = []
    return out


# ---------------------------------------------------------------------------------------
# Events

def gaps_above(stamps, ms):
    """[(from, to)] of consecutive stamps more than `ms` apart."""
    return [(a, b) for a, b in zip(stamps, stamps[1:]) if b - a > ms * MS]


def largest_overlapping(stamps, a, b):
    """The largest spacing of consecutive stamps that overlaps (a, b), as (from, to), or None."""
    i = max(bisect.bisect_right(stamps, a) - 1, 0)
    best = None
    while i + 1 < len(stamps) and stamps[i] < b:
        if stamps[i + 1] > a and (best is None or stamps[i + 1] - stamps[i] > best[1] - best[0]):
            best = (stamps[i], stamps[i + 1])
        i += 1
    return best


def find_events(tick_runs, samples):
    """[{time, gaps: [(from, to, stream)]}]: the gaps above EVENT_MS, merged by MERGE_MS."""
    gaps = [(a, b, "ticks") for ticks in tick_runs for a, b in gaps_above(ticks, EVENT_MS)]
    gaps += [(a, b, "samples") for a, b in gaps_above(samples, EVENT_MS)]
    gaps.sort(key=lambda g: (g[1], g[0]))
    events = []
    for gap in gaps:
        if events and gap[1] - events[-1]["gaps"][-1][1] <= MERGE_MS * MS:
            events[-1]["gaps"].append(gap)
        else:
            events.append({"time": gap[1], "gaps": [gap]})
    return events


def class_of(ns, start, loads):
    if ns <= start + FIRST_S * 1_000_000_000:
        return FIRST
    if loads is None:
        return UNSTRESSED
    return f"{loads.kind} {loads.cls(ns)}"


def exposure(first, last, start, loads):
    """{class: seconds} of the time from `first` to `last`."""
    cuts = {first, last, start + FIRST_S * 1_000_000_000}
    for s, e in (loads.windows if loads is not None else []):
        cuts.update((s, e, e + mr.AFTER_NS))
    cuts = sorted(c for c in cuts if first <= c <= last)
    out = {}
    for a, b in zip(cuts, cuts[1:]):
        key = class_of((a + b) // 2, start, loads)
        out[key] = out.get(key, 0) + (b - a) / 1e9
    return out


def inside(stamps, a, b, extra=0):
    """How many of the sorted stamps lie inside the pause (a, b): from INSIDE_FROM_NS after a to
    INSIDE_TO_NS before b, `extra` more at each edge."""
    lo, hi = a + INSIDE_FROM_NS + extra, b - INSIDE_TO_NS - extra
    if hi < lo:
        return 0
    return bisect.bisect_right(stamps, hi) - bisect.bisect_left(stamps, lo)


def quiet(s, a, b):
    """The longest time with no stamp of any stream of the run that overlaps (a, b)."""
    stamps = sorted([t for ticks in s.ticks for t in ticks] + s.force + s.samples + s.replies + s.commands
                    + s.refused + s.launcher)
    return largest_overlapping(stamps, a, b)


def arrival_gap(telemetry, a, b):
    """The arrival gap, ms, between the last telemetry line stamped at or before `a` and the
    first stamped at or after `b`; None without both."""
    before = [ns for ns, t in telemetry if t <= a]
    after = [ns for ns, t in telemetry if t >= b]
    if not before or not after:
        return None
    return (after[0] - before[-1]) / 1e6


def offset_step(telemetry, a, b, window_ns=200 * MS):
    """(before, after) of arrival minus tNs, ms: the smallest in the 200 ms up to `a` and in
    the 200 ms from `b`; None where there is no line."""
    before = [ns - t for ns, t in telemetry if a - window_ns <= t <= a]
    after = [ns - t for ns, t in telemetry if b <= t <= b + window_ns]
    return (min(before) / 1e6 if before else None, min(after) / 1e6 if after else None)


def judge(event, s):
    """The event with its verdict and what the verdict rests on."""
    span = (min(g[0] for g in event["gaps"]), max(g[1] for g in event["gaps"]))
    all_ticks = [t for ticks in s.ticks for t in ticks]
    by = {"ticks": [g for g in event["gaps"] if g[2] == "ticks"],
          "samples": [g for g in event["gaps"] if g[2] == "samples"]}
    largest = {k: max(v, key=lambda g: g[1] - g[0]) if v else None for k, v in by.items()}
    out = dict(event)
    out["largest_ms"] = max(g[1] - g[0] for g in event["gaps"]) / 1e6
    out["from"], out["to"] = span
    out["ticks_ms"] = (largest["ticks"][1] - largest["ticks"][0]) / 1e6 if largest["ticks"] else None
    out["samples_ms"] = (largest["samples"][1] - largest["samples"][0]) / 1e6 if largest["samples"] else None
    out["inside"] = out["age_us"] = out["arrival_ms"] = out["common"] = out["quiet"] = None
    out["verdict"], out["why"] = "not decided", ""

    if largest["ticks"] is None or largest["samples"] is None:
        paused = "ticks" if largest["ticks"] else "samples"
        other_name = "samples" if paused == "ticks" else "ticks"
        other = s.samples if paused == "ticks" else all_ticks
        went_on = True
        worst = 0.0
        for a, b, _ in by[paused]:
            o = largest_overlapping(other, a, b)
            if o is None:
                went_on = False       # no stamp of the other stream around the gap at all
                continue
            worst = max(worst, (o[1] - o[0]) / 1e6)
        out["other_ms"] = worst
        if went_on and worst <= WENT_ON_MS:
            out["verdict"] = "one process"
            out["why"] = f"{paused} paused, {other_name} went on (largest spacing {worst:.2f} ms)"
        else:
            out["why"] = f"{paused} paused, {other_name} at most {worst:.2f} ms: neither paused nor on time"
        return out

    # Both streams paused: the largest interval two of their gaps share.
    common = None
    for a, b, _ in by["ticks"]:
        for c, d, _ in by["samples"]:
            lo, hi = max(a, c), min(b, d)
            if hi > lo and (common is None or hi - lo > common[1] - common[0]):
                common = (lo, hi)
    if common is None:
        out["why"] = "ticks and samples paused, at different times"
        return out
    out["common"] = common
    out["quiet"] = quiet(s, common[0], common[1])
    counts = {
        "commands": inside(s.commands, common[0], common[1]),
        "REFUSED lines": inside(s.refused, common[0], common[1]),
        "launcher lines": inside(s.launcher, common[0], common[1], LAUNCHER_EXTRA_NS),
    }
    out["inside"] = counts
    ages = [age for ns, age in s.windows if common[0] <= ns <= span[1] + AGE_AFTER_NS]
    out["age_us"] = max(ages) if ages else None
    out["arrival_ms"] = arrival_gap(s.telemetry, common[0], common[1]) if s.telemetry else None
    length_ms = (common[1] - common[0]) / 1e6
    k = bisect.bisect_right(s.samples, common[0]) - 1
    if 0 <= k < len(s.replies) and s.replies[k] - s.samples[k] > WAITING_NS and s.replies[k] > common[0] + INSIDE_TO_NS:
        out["why"] = (f"hand-sim waited {(s.replies[k] - s.samples[k]) / 1e6:.2f} ms for the supervisor's reply: "
                      "its pause is not its own")
    elif any(counts.values()):
        out["verdict"] = "one CPU"
        out["why"] = "inside the shared pause: " + ", ".join(f"{n} {k}" for k, n in counts.items() if n)
    elif (out["age_us"] is not None and out["age_us"] >= AGE_LATE_US
          and (out["arrival_ms"] is None or out["arrival_ms"] >= length_ms - ARRIVAL_SLACK_MS)):
        out["verdict"] = "whole guest"
        out["why"] = f"nothing inside the shared pause; a window sent in the event was {out['age_us']} us old"
    else:
        out["why"] = "nothing inside the shared pause; nothing of CPU 1 has a stamp of its own"
    return out


class Counted:
    """One counted run: its events, judged, and its exposure."""

    def __init__(self, s):
        stamps = [t for ticks in s.ticks for t in ticks] + s.samples
        self.start = s.start
        self.failed = s.failed
        self.kind = s.loads.kind if s.loads is not None else None
        self.windows = len(s.loads.windows) if s.loads is not None else 0
        self.events = []
        for event in find_events(s.ticks, s.samples):
            e = judge(event, s)
            e["class"] = class_of(e["time"], s.start, s.loads)
            # An event that began before a window's start and lasted into the window.
            first = e["gaps"][0]
            e["began_before"] = bool(s.loads is not None and any(first[0] < w <= e["to"] for w, _ in s.loads.windows))
            e["offset"] = offset_step(s.telemetry, e["from"], e["to"]) if s.telemetry else (None, None)
            self.events.append(e)
        self.exposure = exposure(min(stamps), max(stamps), s.start, s.loads) if stamps else {}
        self.clock = clock_of(s, self.events)


def clock_of(s, events):
    """How the host-minus-guest offset moved in a run: (spread ms, movement across the events
    ms, largest change between two consecutive lines ms), or None without host stamps."""
    if len(s.telemetry) < 2:
        return None
    offsets = [(ns - t) / 1e6 for ns, t in s.telemetry]
    across = 0.0
    for e in events:
        before, after = e["offset"]
        if before is not None and after is not None:
            across += abs(after - before)
    return (max(offsets) - min(offsets), across, max(abs(b - a) for a, b in zip(offsets, offsets[1:])))


# ---------------------------------------------------------------------------------------
# All runs below a directory

def run_folders(root):
    """Every directory named run<N> below root, sorted by series and number."""
    found = [p for p in Path(root).rglob("run*") if p.is_dir() and re.fullmatch(r"run\d+", p.name)]
    return sorted(found, key=lambda p: (str(p.parent), int(p.name[3:])))


def examine(run_dir, tick_us):
    """('counted', Counted) | ('VOID' | 'REFUSED' | 'not a run', reason)."""
    run_dir = Path(run_dir)
    if not any(run_dir.glob("*.trace")) and not (run_dir / "host.txt").is_file():
        return "not a run", "neither a step log nor a host.txt"
    verdict, why, _run, _host = mr.verdict_of(run_dir, tick_us)
    if verdict != "VALID":
        return verdict, why
    try:
        return "counted", Counted(read_streams(run_dir))
    except mr.Refused as e:
        return "REFUSED", str(e)


def seconds(ns, start):
    return f"{(ns - start) / 1e9:.3f}"


def ms_text(value):
    return "-" if value is None else f"{value:.2f}"


def build_tables(root, results):
    """[(title, header, rows)] from [(run dir, kind, Counted or reason)]."""
    root = Path(root)
    tables = []
    rows = []
    for path, kind, what in results:
        name = str(path.relative_to(root))
        if kind == "counted":
            note = f"{len(what.events)} event(s), {sum(what.exposure.values()):.1f} s"
            if what.kind:
                note += f", {what.windows} {what.kind} window(s)"
            if what.failed:
                note += ", run Failed by the supervisor"
            rows.append([name, "counted", note])
        else:
            rows.append([name, kind, what])
    tables.append(("Run folders", ["run folder", "", "events and exposure, or the reason"], rows))

    counted = [(p, w) for p, k, w in results if k == "counted"]
    rows = []
    total_events = total_s = 0
    for key, text in CLASS_TEXT:
        events = [e for _, w in counted for e in w.events if e["class"] == key]
        secs = sum(w.exposure.get(key, 0) for _, w in counted)
        runs = sum(1 for _, w in counted if w.exposure.get(key, 0) > 0)
        total_events += len(events)
        total_s += secs
        rows.append([text, runs, len(events), f"{secs:.1f}", f"{len(events) * 60 / secs:.2f}" if secs else "-",
                     ms_text(max((e["largest_ms"] for e in events), default=None))]
                    + [sum(1 for e in events if e["verdict"] == v) for v in VERDICTS])
    all_events = [e for _, w in counted for e in w.events]
    rows.append(["all classes", len(counted), total_events, f"{total_s:.1f}",
                 f"{total_events * 60 / total_s:.2f}" if total_s else "-",
                 ms_text(max((e["largest_ms"] for e in all_events), default=None))]
                + [sum(1 for e in all_events if e["verdict"] == v) for v in VERDICTS])
    tables.append((f"Events by class ({LABEL}; an event: a tick spacing or a sample cadence above {EVENT_MS} ms, "
                   f"merged within {MERGE_MS} ms)",
                   ["class", "runs with such time", "events", "seconds", "events a minute", "largest gap ms"] + VERDICTS,
                   rows))

    series = {}
    for path, w in counted:
        s = series.setdefault(str(path.parent.relative_to(root)), [0, 0, 0.0])
        s[0] += 1
        s[1] += len(w.events)
        s[2] += sum(w.exposure.values())
    rows = [[name, runs, events, f"{secs:.1f}", f"{events * 60 / secs:.2f}" if secs else "-"]
            for name, (runs, events, secs) in sorted(series.items())]
    tables.append(("Events by series folder", ["series folder", "counted runs", "events", "seconds", "events a minute"], rows))

    rows = []
    for path, w in counted:
        for e in w.events:
            c = e["common"]
            n = e["inside"]
            before, after = e["offset"]
            rows.append([
                str(path.relative_to(root)), seconds(e["time"], w.start), dict(CLASS_TEXT)[e["class"]]
                + (" (began before a window's start and lasted into it)" if e["began_before"] else ""),
                len(e["gaps"]), ms_text(e["ticks_ms"]), ms_text(e["samples_ms"]),
                f"{seconds(c[0], w.start)} to {seconds(c[1], w.start)}" if c else "-",
                f"{(e['quiet'][1] - e['quiet'][0]) / 1e6:.2f}" if e["quiet"] else "-",
                f"{n['commands']}/{n['REFUSED lines']}/{n['launcher lines']}" if n else "-",
                "-" if e["age_us"] is None else e["age_us"], ms_text(e["arrival_ms"]),
                "-" if before is None or after is None else f"{after - before:+.1f}",
                e["verdict"], e["why"]])
    tables.append(("Every event", ["run", "at s", "class", "gaps", "largest tick spacing ms", "largest sample cadence ms",
                                   "shared pause s", "longest time with no stamp at all ms",
                                   "inside: commands/REFUSED/launcher", "oldest window in the event us",
                                   "arrival gap across ms", "offset step ms", "verdict", "why"], rows))

    rows = []
    for path, w in counted:
        if w.clock is not None:
            spread, across, step = w.clock
            rows.append([str(path.relative_to(root)), len(w.events), f"{spread:.1f}", f"{across:.1f}", f"{step:.1f}"])
    tables.append(("The clock: arrival on the host minus tNs, per run with host stamps",
                   ["run", "events", "moved in the run ms (largest minus smallest)",
                    "of that across the events ms (sum of the steps)", "largest change between two lines ms"], rows))
    return tables


def around(run_dir, at_s, out=sys.stdout):
    """Print every stream of one run in the AROUND_S seconds to each side of a moment."""
    s = read_streams(run_dir)
    lo, hi = s.start + int((at_s - AROUND_S) * 1e9), s.start + int((at_s + AROUND_S) * 1e9)

    def cut(stamps):
        return [x for x in stamps if lo <= x <= hi]

    def line(name, stamps):
        stamps = cut(stamps)
        best = max(zip(stamps, stamps[1:]), key=lambda g: g[1] - g[0], default=None)
        text = "-" if best is None else (f"largest spacing {(best[1] - best[0]) / 1e6:.2f} ms, "
                                         f"{seconds(best[0], s.start)} to {seconds(best[1], s.start)}")
        print(f"{name:34} {len(stamps):6} stamps  {text}", file=out)

    print(f"{run_dir}: {at_s - AROUND_S:.3f} s to {at_s + AROUND_S:.3f} s after the supervisor's start ({LABEL})", file=out)
    if s.loads is not None:
        for a, b in s.loads.windows:
            if b >= lo - 2_000_000_000 and a <= hi + 2_000_000_000:
                print(f"{s.loads.kind} window {seconds(a, s.start)} to {seconds(b, s.start)}", file=out)
    line("supervisor ticks (CPU 0, 40)", [t for ticks in s.ticks for t in ticks])
    line("force inputs at the supervisor", s.force)
    line("hand-sim samples (CPU 0, 20)", s.samples)
    waits = [(r - x) / 1e6 for x, r in zip(s.samples, s.replies) if lo <= x <= hi]
    if waits:
        print(f"{'hand-sim sample to reply':34} {len(waits):6} samples largest {max(waits):.2f} ms, "
              f"{sum(1 for w in waits if w > 1)} above 1 ms", file=out)
    line("telemetry tNs (hand-sim, 5)", [t for _, t in s.telemetry])
    line("command inputs (from CPU 1)", s.commands)
    line("launcher lines (ms, not pinned)", s.launcher)
    line("REFUSED lines (the flooder's)", s.refused)
    arrivals = [(ns, t) for ns, t in s.telemetry if lo <= t <= hi]
    if len(arrivals) > 1:
        g = max(zip(arrivals, arrivals[1:]), key=lambda p: p[1][0] - p[0][0])
        print(f"{'telemetry arrival on the host':34} {len(arrivals):6} lines   largest gap {(g[1][0] - g[0][0]) / 1e6:.2f} ms, "
              f"ending at the line stamped {seconds(g[1][1], s.start)}", file=out)
    for e in (judge(ev, s) for ev in find_events(s.ticks, s.samples)):
        if not lo <= e["time"] <= hi:
            continue
        c = e["common"]
        before, after = offset_step(s.telemetry, e["from"], e["to"]) if s.telemetry else (None, None)
        print(f"event at {seconds(e['time'], s.start)}: {len(e['gaps'])} gap(s) from {seconds(e['from'], s.start)} to "
              f"{seconds(e['to'], s.start)}; ticks {ms_text(e['ticks_ms'])} ms, samples {ms_text(e['samples_ms'])} ms; "
              f"shared pause {seconds(c[0], s.start) + ' to ' + seconds(c[1], s.start) if c else '-'}; "
              f"no stamp at all {seconds(e['quiet'][0], s.start) + ' to ' + seconds(e['quiet'][1], s.start) if e['quiet'] else '-'}; "
              f"inside {e['inside']}; oldest window in the event {e['age_us']} us; arrival gap across {ms_text(e['arrival_ms'])} ms; "
              f"offset before {ms_text(before)} after {ms_text(after)} ms; verdict {e['verdict']}: {e['why']}", file=out)
        for a, b, name in e["gaps"]:
            print(f"    {name:8} {seconds(a, s.start)} to {seconds(b, s.start)}  {(b - a) / 1e6:.2f} ms", file=out)
    for ns, age in s.windows:
        if lo <= ns <= hi and age >= 1000:
            print(f"window age {age} us, its command stamped at {seconds(ns, s.start)}", file=out)


# ---------------------------------------------------------------------------------------
# --host-probe

class Probe:
    """A host probe's log: every list sorted by stamp (host monotonic ns)."""

    def __init__(self):
        self.S = []     # (ns, late us)
        self.Q = []     # (ns, wait us, tid, comm)
        self.P = []     # (ns, pid)
        self.A = []     # ns
        self.M = []     # (ns, majflt, pswpin, pswpout)
        self.bad = 0    # lines of no known kind
        self.all = []   # every stamp


def read_probe(path):
    probe = Probe()
    for line in Path(path).read_text(errors="replace").splitlines():
        f = line.split()
        if not f:
            continue
        try:
            ns = int(f[1])
            if f[0] == "S" and len(f) == 3:
                probe.S.append((ns, int(f[2])))
            elif f[0] == "Q" and len(f) >= 5 and f[3] == "tid":
                probe.Q.append((ns, int(f[2]), int(f[4]), " ".join(f[5:])))
            elif f[0] == "P" and len(f) == 3:
                probe.P.append((ns, int(f[2])))
            elif f[0] == "A" and len(f) == 2:
                probe.A.append(ns)
            elif f[0] == "M" and len(f) == 5:
                probe.M.append((ns, int(f[2]), int(f[3]), int(f[4])))
            else:
                probe.bad += 1
                continue
            probe.all.append(ns)
        except (IndexError, ValueError):
            probe.bad += 1
    for rows in (probe.S, probe.Q, probe.P, probe.A, probe.M, probe.all):
        rows.sort()
    return probe


def host_window(telemetry, a, b):
    """The host window of the guest interval [a, b], or None when it cannot be placed.
    telemetry: [(arrival ns, tNs)]."""
    before = [ns for ns, t in telemetry if t <= a]
    after = [ns for ns, t in telemetry if t >= b]
    if not before or not after:
        return None
    return (max(before) - HOST_WIDEN_NS, min(after) + HOST_WIDEN_NS)


def s_overlaps(line, window):
    return line[0] >= window[0] and line[0] - line[1] * 1000 <= window[1]


def q_overlaps(line, window):
    return line[0] >= window[0] and line[0] - Q_COVER_NS <= window[1]


def host_word(probe, window, run_from):
    """{word, s_us, q_us, q_comm, m, pid, note} of one event; run_from: the arrival of the
    run's first telemetry line."""
    out = {"word": "no probe record", "s_us": None, "q_us": None, "q_comm": "", "m": [], "pid": None,
           "note": "", "window": window}
    if window is None:
        out["note"] = "the event cannot be placed on the host clock: no telemetry line on one side of it"
        return out
    lo, hi = window
    if bisect.bisect_right(probe.all, hi + PROBE_NEAR_NS) == bisect.bisect_left(probe.all, lo - PROBE_NEAR_NS):
        out["note"] = f"no line of the probe within {PROBE_NEAR_NS // 1_000_000_000} s of the event"
        return out
    found = [p for p in probe.P if p[0] <= hi]
    if not found:
        out["note"] = "no P line before the event"
        return out
    out["pid"] = found[-1][1]
    if run_from is not None and found[-1][0] > run_from:
        out["note"] = f"the probe found QEMU (pid {found[-1][1]}) only after the run's first telemetry line"
        return out
    late = [s for s in probe.S if s_overlaps(s, window)]
    waited = [q for q in probe.Q if q_overlaps(q, window)]
    if late:
        out["s_us"] = max(s[1] for s in late)
    if waited:
        worst = max(waited, key=lambda q: q[1])
        out["q_us"], out["q_comm"] = worst[1], worst[3]
    out["m"] = [m for m in probe.M if lo - M_NEAR_NS <= m[0] <= hi + M_NEAR_NS]
    out["word"] = ("both" if late and waited else "host late" if late else
                   "QEMU thread waited" if waited else "neither seen")
    return out


class Probed:
    """One counted run against the probe: every event's host word, and the probe's S and Q
    lines inside the run's host interval by class."""

    def __init__(self, s, stop_ns, probe):
        self.run = Counted(s)
        telemetry = sorted(s.telemetry)
        arrivals = [ns for ns, _ in telemetry]
        self.host_from = arrivals[0] if arrivals else None
        self.host_to = stop_ns if stop_ns is not None else (arrivals[-1] if arrivals else None)
        for e in self.run.events:
            e["host"] = host_word(probe, host_window(telemetry, e["from"], e["to"]), self.host_from)
        windows = [e["host"]["window"] for e in self.run.events if e["host"]["window"] is not None]
        self.lines = {}     # class -> {"S": [late us], "Q": [wait us], "S outside": n, "Q outside": n}
        if self.host_from is None:
            return

        def cls(ns):
            i = max(bisect.bisect_right(arrivals, ns) - 1, 0)
            return class_of(telemetry[i][1] + ns - arrivals[i], s.start, s.loads)

        for kind, rows, overlaps in (("S", probe.S, s_overlaps), ("Q", probe.Q, q_overlaps)):
            for row in rows:
                if self.host_from <= row[0] <= self.host_to:
                    c = self.lines.setdefault(cls(row[0]), {"S": [], "Q": [], "S outside": 0, "Q outside": 0})
                    c[kind].append(row[1])
                    if not any(overlaps(row, w) for w in windows):
                        c[kind + " outside"] += 1


def examine_probed(run_dir, tick_us, probe):
    """examine() with the probe: ('counted', Probed) | (the other kinds, reason)."""
    run_dir = Path(run_dir)
    if not any(run_dir.glob("*.trace")) and not (run_dir / "host.txt").is_file():
        return "not a run", "neither a step log nor a host.txt"
    verdict, why, _run, host = mr.verdict_of(run_dir, tick_us)
    if verdict != "VALID":
        return verdict, why
    stop = host.get("stop_host_ns", "").strip()
    try:
        return "counted", Probed(read_streams(run_dir), int(stop) if stop.isdigit() else None, probe)
    except mr.Refused as e:
        return "REFUSED", str(e)


def us_ms(us):
    return "-" if us is None else f"{us / 1000:.1f}"


def host_tables(root, results, probe):
    """[(title, header, rows)] from [(run dir, kind, Probed or reason)]."""
    root = Path(root)
    counted = [(p, w) for p, k, w in results if k == "counted"]
    tables = []
    rows = []
    for path, kind, what in results:
        name = str(path.relative_to(root))
        if kind != "counted":
            rows.append([name, kind, what])
            continue
        if what.host_from is None:
            note = "no host stamps: its events cannot be placed, no probe line counted"
        else:
            note = (f"{len(what.run.events)} event(s); host interval {(what.host_to - what.host_from) / 1e9:.1f} s, "
                    f"{sum(len(c['S']) for c in what.lines.values())} S and "
                    f"{sum(len(c['Q']) for c in what.lines.values())} Q line(s) in it")
        rows.append([name, "counted", note])
    tables.append((f"Run folders (probe log: {len(probe.S)} S, {len(probe.Q)} Q, {len(probe.P)} P, {len(probe.A)} A, "
                   f"{len(probe.M)} M line(s), {probe.bad} of no known kind)",
                   ["run folder", "", "events and probe lines, or the reason"], rows))

    rows = []
    for path, w in counted:
        for e in w.run.events:
            h = e["host"]
            rows.append([
                str(path.relative_to(root)), seconds(e["time"], w.run.start), dict(CLASS_TEXT)[e["class"]],
                e["verdict"], f"{e['largest_ms']:.2f}", f"{(e['to'] - e['from']) / 1e6:.2f}",
                "-" if h["window"] is None else f"{(h['window'][1] - h['window'][0]) / 1e6:.1f}",
                h["word"], us_ms(h["s_us"]), us_ms(h["q_us"]), h["q_comm"] or "-",
                "; ".join(f"majflt +{m[1]} pswpin +{m[2]} pswpout +{m[3]}" for m in h["m"]) or "-",
                h["note"] or "-"])
    tables.append((f"1. Every event against the probe ({LABEL}; host figures are the laptop's own; window = the event's "
                   f"interval on the host clock and {HOST_WIDEN_NS // MS} ms on each side)",
                   ["run", "at s", "class", "verdict", "largest gap ms", "first gap's start to last gap's end ms",
                    "host window ms", "host word", "largest S lateness ms", "largest Q wait ms", "that thread",
                    f"M lines within {M_NEAR_NS // 1_000_000_000} s", "note"], rows))

    rows = []
    total = {"events": 0, "s": 0.0, "S": [], "Q": [], "S outside": 0, "Q outside": 0}
    for path, w in counted:
        for key, text in CLASS_TEXT:
            secs = w.run.exposure.get(key, 0)
            c = w.lines.get(key, {"S": [], "Q": [], "S outside": 0, "Q outside": 0})
            events = sum(1 for e in w.run.events if e["class"] == key)
            if not secs and not events and not c["S"] and not c["Q"]:
                continue
            rows.append([str(path.relative_to(root)), text, events, f"{secs:.1f}", len(c["S"]),
                         us_ms(max(c["S"], default=None)), len(c["Q"]), us_ms(max(c["Q"], default=None)),
                         c["S outside"], c["Q outside"]])
            total["events"] += events
            total["s"] += secs
            for k in ("S", "Q"):
                total[k] += c[k]
                total[k + " outside"] += c[k + " outside"]
    rows.append(["all counted runs", "all classes", total["events"], f"{total['s']:.1f}", len(total["S"]),
                 us_ms(max(total["S"], default=None)), len(total["Q"]), us_ms(max(total["Q"], default=None)),
                 total["S outside"], total["Q outside"]])
    tables.append(("2. Per run and class: events, and the probe's lines in the run's host interval "
                   "(seconds: guest time from the run's first to its last tick or sample; a line's class: "
                   "that of the guest time its stamp maps to)",
                   ["run", "class", "events", "seconds", "S lines", "largest S ms", "Q lines", "largest Q ms",
                    "S overlapping no event's window", "Q overlapping no event's window"], rows))

    events = [e for _, w in counted for e in w.run.events]
    rows = [[v] + [sum(1 for e in events if e["verdict"] == v and e["host"]["word"] == h) for h in HOST_WORDS]
            + [sum(1 for e in events if e["verdict"] == v)] for v in VERDICTS]
    rows.append(["all verdicts"] + [sum(1 for e in events if e["host"]["word"] == h) for h in HOST_WORDS] + [len(events)])
    tables.append(("3. Verdict word against host word, events", ["verdict"] + HOST_WORDS + ["all"], rows))
    return tables


def host_probe(log, root):
    try:
        probe = read_probe(log)
    except OSError as e:
        print(f"stall_cases: {e}", file=sys.stderr)
        return 1
    tick_us = mr.default_tick_ms() * 1000
    results = [(path,) + examine_probed(path, tick_us, probe) for path in run_folders(root)]
    tables = host_tables(root, results, probe)
    counted = [w for _, k, w in results if k == "counted"]
    n = sum(len(w.run.events) for w in counted)
    secs = sum(sum(w.run.exposure.values()) for w in counted)
    last = f"{n} event(s) in {secs:.1f} s of {len(counted)} counted run(s); every event has one host word\n"
    text = "".join(mr.table_text(title, header, rows) for title, header, rows in tables) + last
    md = "".join(mr.table_md(title, header, rows) for title, header, rows in tables) + "\n" + last
    sys.stdout.write(text)
    (Path(root) / "host-probe.txt").write_text(text)
    (Path(root) / "host-probe.md").write_text(md)
    return 0 if counted else 1


def main(argv):
    args = argv[1:]
    if len(args) == 3 and args[0] == "--host-probe" and Path(args[2]).is_dir():
        return host_probe(Path(args[1]), Path(args[2]))
    if len(args) == 3 and args[0] == "--around":
        try:
            around(Path(args[1]), float(args[2]))
        except (mr.Refused, ValueError) as e:
            print(f"stall_cases: {e}", file=sys.stderr)
            return 1
        return 0
    if len(args) != 1 or args[0].startswith("-") or not Path(args[0]).is_dir():
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        return 2
    root = Path(args[0])
    tick_us = mr.default_tick_ms() * 1000
    results = []
    for path in run_folders(root):
        kind, what = examine(path, tick_us)
        results.append((path, kind, what))
    tables = build_tables(root, results)
    text = "".join(mr.table_text(title, header, rows) for title, header, rows in tables)
    md = "".join(mr.table_md(title, header, rows) for title, header, rows in tables)
    sys.stdout.write(text)
    out = root / "stalls"
    out.mkdir(exist_ok=True)
    (out / "stalls.txt").write_text(text)
    (out / "stalls.md").write_text(md)
    return 0 if any(kind == "counted" for _, kind, _ in results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
