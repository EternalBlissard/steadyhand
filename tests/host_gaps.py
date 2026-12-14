#!/usr/bin/env python3
"""Arrival gaps on the host of telemetry lines and launcher lines of a measurement series.

    tests/host_gaps.py <series dir>

Reads the VALID runs (tests/measure_report.py's verdict, unchanged) of a series of
qnx/measure.sh. Besides that tool's files a run directory holds:

    telemetry.txt      the lines tests/telemetry_listen.py printed
    telemetry.stamps   per line `<host ns> <connection number> <seq>` (the same tool)
    status-lines.txt   the launcher's standard output as it came through the ssh session
    status.stamps      per complete line `<host ns> <byte length> <status|events|other>`
                       (tests/stamp_lines.py)
    host.txt           with a line `stop_host_ns <ns>`, written right before the launcher was
                       told to end

Every stamp is the host's time.monotonic_ns() when the host reader had the line whole.
Stamp i belongs to line i. A run whose stamps and lines do not pair is listed as

    host-gaps NOT CHECKED run <N>: <why>

and is in no figure: another number of stamps than lines, a `seq`, length or kind that does
not match, a stamp smaller than the one before, no telemetry line, no `stop_host_ns`. Lines
that arrived after stop_host_ns, and gaps that end there, are left out and counted.

Quantities, milliseconds:
    H1  telemetry gap: arrival of a telemetry line minus the arrival of the one before, same
        connection. A gap across a new connection is not in H1; it is listed per run.
    H2  status gap: the same between consecutive `@status` lines.
    H3  frame-making gap: the same between telemetry and `@status` lines taken together in
        the order of their arrival, from the first telemetry line on.
    H4  events lateness, per `@events` line with entries, computed as host/bridge.py does it
        (Feed._store and late_ms): arrival in ms minus tick * tickMs of the line's oldest
        entry is the line's delay; the lateness is the delay minus the smallest delay among
        the lines of the 60 s up to it, itself included. tickMs is the last `@status` line's;
        no lateness before the first one. Every value is kept, not only those above the
        bridge's limit.
    H5  telemetry delay over the run's smallest: arrival minus the line's tNs (the guest's
        CLOCK_MONOTONIC stamp of the force sample), minus the run's smallest such difference.
        That smallest difference is used as the run's offset between the two clocks.

A run under the starvation load: every value goes to one of measure_report.py's three
classes (in a load, after a load, between loads) by the guest time of the line that ends it.
For a telemetry line that is its tNs; for a launcher line its arrival minus the run's clock
offset, which is good only to H5's spread. A run under the event-request flood
(qnx/measure.sh events): the same with that tool's flood windows and classes (in a flood, after
a flood, between floods). In a flood the launcher writes a `@status` line whenever the
supervisor's count of refused messages changed, so H2 and H3 there are not the 250 ms period.

Per quantity and class, per run and over all runs in the figures: count, median, 99th and
99.9th percentile (nearest rank), largest, and how many values are above 250, 500 and 1000
ms. Per run and quantity the 5 largest values with guest time and class. No value is removed
and no limit is chosen or proposed.

Prints the tables and writes them to <series dir>/host-gaps.txt and host-gaps.md, anew every
time. Exit status 0 when at least one run is in the figures, else 1; 2 on a usage error.

Measured without the bridge and without a browser. Arrival times on a laptop of lines from a
QEMU guest, never hardware figures.
"""
import collections
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import measure_report as mr  # noqa: E402

LABEL = "arrival on the host of lines from a QEMU guest on a laptop"
ABOVE_MS = (250, 500, 1000)
LATE_BASE_WINDOW_MS = 60_000     # host/bridge.py
LARGEST = 5
QUANTITIES = [
    ("H1", "H1 Telemetry gap (consecutive telemetry lines of one connection)"),
    ("H2", "H2 Status gap (consecutive @status lines)"),
    ("H3", "H3 Frame-making gap (telemetry and @status lines together)"),
    ("H4", "H4 Events lateness (as the bridge computes it; every value)"),
    ("H5", "H5 Telemetry delay over the run's smallest"),
]
UNLOADED = [("all", "")]
HEADER = ["run", "count", "median", "99th", "99.9th", "largest"] + [f"above {n}" for n in ABOVE_MS]


class NotChecked(Exception):
    """The run's stamps and lines do not pair."""


def lateness(history, now_ms, delay_ms):
    """host/bridge.py's late_ms without its limit: the delay over the smallest delay of the
    last LATE_BASE_WINDOW_MS, this one included. `history`: a deque this call adds to and
    prunes."""
    history.append((now_ms, delay_ms))
    while history[0][0] < now_ms - LATE_BASE_WINDOW_MS:
        history.popleft()
    return delay_ms - min(delay for _, delay in history)


def read_stamps(path, fields):
    try:
        lines = Path(path).read_text().splitlines()
    except OSError as e:
        raise NotChecked(f"{Path(path).name}: {e.strerror}") from e
    out = []
    for n, line in enumerate(lines, 1):
        f = line.split()
        if len(f) != fields or not f[0].isdigit():
            raise NotChecked(f"{Path(path).name} line {n}: not a stamp line")
        if out and int(f[0]) < out[-1][0]:
            raise NotChecked(f"{Path(path).name} line {n}: the stamp is smaller than the one before")
        out.append((int(f[0]), f[1], f[2]))
    return out


def read_telemetry(run_dir):
    """[(arrival ns, connection, seq, tNs)] of every telemetry line, in order."""
    path = Path(run_dir) / "telemetry.txt"
    try:
        lines = [x for x in path.read_text(errors="replace").splitlines()
                 if not x.startswith("telemetry_listen:")]
    except OSError as e:
        raise NotChecked(f"telemetry.txt: {e.strerror}") from e
    stamps = read_stamps(Path(run_dir) / "telemetry.stamps", 3)
    if len(lines) != len(stamps):
        raise NotChecked(f"telemetry.txt has {len(lines)} lines, telemetry.stamps has {len(stamps)}")
    out = []
    for n, (text, (ns, conn, seq)) in enumerate(zip(lines, stamps), 1):
        try:
            line = json.loads(text)
            line_seq, t_ns = line["seq"], line["tNs"]
        except (ValueError, KeyError, TypeError):
            raise NotChecked(f"telemetry.txt line {n}: not a telemetry line") from None
        if not conn.isdigit() or str(line_seq) != seq:
            raise NotChecked(f"telemetry line {n}: seq {line_seq}, its stamp says {seq}")
        if not isinstance(t_ns, int):
            raise NotChecked(f"telemetry.txt line {n}: tNs is not a whole number")
        out.append((ns, int(conn), line_seq, t_ns))
    if not out:
        raise NotChecked("no telemetry line")
    return out


def read_launcher(run_dir):
    """[(arrival ns, kind, text)] of every complete line of status-lines.txt, in order."""
    path = Path(run_dir) / "status-lines.txt"
    try:
        *lines, _unfinished = path.read_bytes().split(b"\n")
    except OSError as e:
        raise NotChecked(f"status-lines.txt: {e.strerror}") from e
    stamps = read_stamps(Path(run_dir) / "status.stamps", 3)
    if len(lines) != len(stamps):
        raise NotChecked(f"status-lines.txt has {len(lines)} complete lines, status.stamps has {len(stamps)}")
    out = []
    for n, (raw, (ns, length, kind)) in enumerate(zip(lines, stamps), 1):
        is_kind = "status" if raw.startswith(b"@status ") else "events" if raw.startswith(b"@events ") else "other"
        if str(len(raw)) != length or is_kind != kind:
            raise NotChecked(f"status-lines.txt line {n}: {len(raw)} bytes, {is_kind}; its stamp says {length}, {kind}")
        out.append((ns, kind, raw.decode("utf-8", "replace")))
    return out


class Gaps:
    """The quantities of one run. values[key] = [(ms, guest ns of the line that ends it, class)]."""

    def __init__(self):
        self.values = {key: [] for key, _ in QUANTITIES}
        self.facts = {}
        self.across = []       # gaps across a new connection, ms
        self.loaded = False
        self.kind = None       # "load" or "flood" for a run with windows


def load_gaps(run_dir, loads=None):
    """A Gaps, or NotChecked. `loads`: measure_report.Loads of a run under the load, or None."""
    host = mr.read_host(run_dir)
    stop = host.get("stop_host_ns", "")
    if not stop.strip().isdigit():
        raise NotChecked("no stop_host_ns line in host.txt")
    stop = int(stop)
    telemetry_all = read_telemetry(run_dir)
    launcher_all = read_launcher(run_dir)
    telemetry = [t for t in telemetry_all if t[0] <= stop]
    launcher = [x for x in launcher_all if x[0] <= stop]
    if not telemetry:
        raise NotChecked("no telemetry line before stop_host_ns")

    out = Gaps()
    out.loaded = loads is not None
    out.kind = loads.kind if loads is not None else None
    offset = min(ns - t_ns for ns, _, _, t_ns in telemetry)

    def cls(guest_ns):
        return loads.cls(guest_ns) if loads is not None else "all"

    def add(key, ms, guest_ns):
        out.values[key].append((ms, guest_ns, cls(guest_ns)))

    for ns, _, _, t_ns in telemetry:
        add("H5", (ns - t_ns - offset) / 1e6, t_ns)
    for a, b in zip(telemetry, telemetry[1:]):
        if a[1] == b[1]:
            add("H1", (b[0] - a[0]) / 1e6, b[3])
        else:
            out.across.append(round((b[0] - a[0]) / 1e6, 1))

    status = [(ns, ns - offset) for ns, kind, _ in launcher if kind == "status"]
    for a, b in zip(status, status[1:]):
        add("H2", (b[0] - a[0]) / 1e6, b[1])
    first = telemetry[0][0]
    frames = sorted([(ns, t_ns) for ns, _, _, t_ns in telemetry] + [s for s in status if s[0] >= first])
    for a, b in zip(frames, frames[1:]):
        add("H3", (b[0] - a[0]) / 1e6, b[1])

    tick_ms = None
    history = collections.deque()
    with_entries = unread = before_status = 0
    for ns, kind, text in launcher:
        if kind == "other":
            continue
        try:
            line = json.loads(text[8:])
            if kind == "status":
                if isinstance(line["tickMs"], int) and line["tickMs"] > 0:
                    tick_ms = line["tickMs"]
                continue
            entries = line["e"]
            tick = entries[0][2] if entries else None
            if entries and not isinstance(tick, int):
                raise TypeError
        except (ValueError, KeyError, TypeError, IndexError):
            unread += 1
            continue
        if not entries:
            continue
        with_entries += 1
        if tick_ms is None:
            before_status += 1
            continue
        now_ms = ns / 1e6
        add("H4", lateness(history, now_ms, now_ms - tick * tick_ms), ns - offset)

    connections = sorted({t[1] for t in telemetry})
    kinds = collections.Counter(kind for _, kind, _ in launcher)
    out.facts = {
        "telemetry lines": len(telemetry),
        "connections": len(connections),
        "gaps across a new connection, ms": ", ".join(str(x) for x in out.across) or "-",
        "@status lines": kinds["status"],
        "@events lines": kinds["events"],
        "@events lines with entries": with_entries,
        "of those before the first @status": before_status,
        "other launcher lines": kinds["other"],
        "launcher lines not understood": unread,
        "telemetry lines after the stop, left out": len(telemetry_all) - len(telemetry),
        "launcher lines after the stop, left out": len(launcher_all) - len(launcher),
        "clock offset used, ns": offset,
    }
    return out


# ---------------------------------------------------------------------------------------
# Tables

def ms(value):
    return "-" if value is None else f"{value:.1f}"


def stat_row(name, values):
    count, _, median, p99, p999, largest = mr.stats(values)
    return [name, str(count), ms(median), ms(p99), ms(p999), ms(largest)] + \
        [str(sum(1 for x in values if x > n)) for n in ABOVE_MS]


def build_tables(checked):
    """[(title, header, rows)] from [(run name, Gaps)]."""
    tables = []
    if not checked:
        return tables
    keys = list(checked[0][1].facts)
    tables.append((f"Per run: lines and connections. {LABEL}",
                   ["run"] + keys, [[name] + [str(g.facts[k]) for k in keys] for name, g in checked]))
    for kind in (None, "load", "flood"):
        group = [(n, g) for n, g in checked if g.kind == kind]
        loaded = kind is not None
        if not group:
            continue
        total = f"all {len(group)} runs" + (f" under the {kind}" if loaded else "")
        classes = mr.classes_of(kind) if loaded else UNLOADED
        for key, title in QUANTITIES:
            for cls, text in classes:
                def pick(g, key=key, cls=cls):
                    return [x for x, _, c in g.values[key] if c == cls]
                rows = [stat_row(name, pick(g)) for name, g in group]
                rows.append(stat_row(total, [x for _, g in group for x in pick(g)]))
                tables.append((f"{title}{'; ' + text if text else ''}. {LABEL}, milliseconds; the last three "
                               "columns count the values above 250, 500 and 1000 ms", HEADER, rows))
        for key, title in QUANTITIES:
            rows = []
            for name, g in group:
                top = sorted(g.values[key], key=lambda v: -v[0])[:LARGEST]
                rows += [[name, ms(x), f"{guest_ns / 1e9:.3f}"] + ([dict(classes)[c]] if loaded else [])
                         for x, guest_ns, c in top]
            tables.append((f"{title}: each run's {LARGEST} largest. {LABEL}, milliseconds; guest time in "
                           "seconds of the guest's CLOCK_MONOTONIC (a launcher line's through the clock offset)",
                           ["run", "ms", "guest time s"] + (["class"] if loaded else []), rows))
    return tables


def main(argv):
    if len(argv) != 2 or not Path(argv[1]).is_dir():
        print("usage: host_gaps.py <series dir>", file=sys.stderr)
        return 2
    series = Path(argv[1])
    tick_us = mr.default_tick_ms() * 1000
    dirs = sorted((d for d in series.iterdir() if d.is_dir() and mr.run_number(d) is not None), key=mr.run_number)
    checked, notes = [], []
    for d in dirs:
        verdict, reason, run, _ = mr.verdict_of(d, tick_us)
        if verdict != "VALID":
            notes.append(f"  {d.name}: {verdict}, in no figure" + (f": {reason}" if reason else ""))
            continue
        try:
            checked.append((d.name, load_gaps(d, run.loads)))
        except NotChecked as e:
            notes.append(f"host-gaps NOT CHECKED run {mr.run_number(d)}: {e}")
    header = (series / "series.txt").read_text().splitlines() if (series / "series.txt").is_file() else []
    tables = build_tables(checked)
    summary = [f"host-gaps: {len(dirs)} run(s), {len(checked)} in the figures. Every figure: {LABEL}; no bridge "
               "and no browser ran; no limit is chosen here."] + notes
    for name, g in checked:
        parts = []
        for key in ("H1", "H2", "H3"):
            values = [x for x, _, _ in g.values[key]]
            parts.append(f"{key} largest {ms(max(values) if values else None)} ms, above 250/500/1000: "
                         + "/".join(str(sum(1 for x in values if x > n)) for n in ABOVE_MS))
        summary.append(f"  {name}: {g.facts['connections']} connection(s); " + "; ".join(parts))
    text = "\n".join(header + [""] if header else []) + "\n".join(mr.table_text(*t) for t in tables) \
        + "\n" + "\n".join(summary) + "\n"
    (series / "host-gaps.txt").write_text(text)
    md = [f"Every figure: {LABEL}. No bridge and no browser ran.", ""]
    md += [line.lstrip("# ") + "  " for line in header] + [""]
    md += [mr.table_md(*t) for t in tables] + summary
    (series / "host-gaps.md").write_text("\n".join(md) + "\n")
    sys.stdout.write(text)
    return 0 if checked else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
