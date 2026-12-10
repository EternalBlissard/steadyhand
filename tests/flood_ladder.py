#!/usr/bin/env python3
"""Summary of the event-request flood at rising rates (qnx/flood-ladder.sh, `make measure-ladder`).

    tests/flood_ladder.py <ladder dir>

<ladder dir>/steps.txt is written by qnx/flood-ladder.sh, one line per step and in the order
of the ladder:

    step <rate> ran <series dir name> exit <n>      a series of `qnx/measure.sh events` with
                                                    FLOOD_RATE=<rate>; the directory is beside
                                                    the ladder directory
    step <rate> not-run <why>                       the step was not run (a stop rule)
    stop <why>                                      the ladder stopped here
    # ...                                           comment

Every run of every step is read with tests/measure_report.py (verdict, records, table F) and
tests/host_gaps.py (H1, H2, H4); there is no second parser here. Per step it gives the asked
rate, the achieved rate (requests sent over the flood's own elapsed time; smallest and median
flood), how the flooders ended, the quantities below and a verdict.

What counts as an effect. Every threshold was fixed before any run was made and is a constant
below; this tool chooses no limit of the system and proposes none. A flood's window is the
flood itself and the 1000 ms after its end. A threshold is met by a flood when:

    1 ring loss          an `@events` line the launcher wrote in the window has a `lost` range
    2 events lateness    more than 1% of the window's events lines (H4) are above 500 ms
    3 tick spacing       a spacing above 20 ms in the window (a run's count of timer overruns
                         is taken per run: every overrun is one occurrence; in a run the
                         supervisor Failed the count cannot be placed before or after the
                         Fail and is given with the Fail, not counted)
    4 force age          an age above 5 ms in the window, or fewer than 190 force samples in
                         the flood
    5 command delay      a command-to-application delay (4a) above 15 ms in the window, or
                         fewer than 38 commands in the flood
    6 mode               a change out of ACTIVE in the window that is not within 10 ms of the
                         run's 5 s grid (the grid's phase: the median of the times, modulo
                         5000 ms since the supervisor's start, of the run's changes out of
                         ACTIVE; the distance is taken to the whole millisecond, so a change
                         one 10 ms tick early or late is on the grid)
    7 run Failed         the supervisor Failed the run (counts at once, whichever flood)
    8 flooder            it sent fewer than 98% of rate * 2 requests, was ended by its timer
                         (a start line and no end line) or stopped on an answer other than
                         EPERM. Asked `max`: no threshold on the count
    9 launcher and host  `held` grew, an `event request FAILED` or `status request FAILED`
                         line, an H1 gap above 250 ms or an H2 gap above 1000 ms in the window
                         (per run, one occurrence each: the launcher's exit status not 0, a
                         stop that was not clean)

An effect of a step: the threshold met in at least 2 of the step's floods (occurrences counted
per run are added). Met once only: listed as "once", not in the verdict. A run the supervisor
Failed is VALID and is an effect at once; no timing figure is taken from after its Fail (a
flood that starts after the Fail is in no figure, one the Fail falls into is cut there and its
two counts of samples are not judged). A REFUSED run is in no figure but its flooders' endings
are counted (8); a VOID run is in nothing.

Prints the tables and writes them to <ladder dir>/ladder.txt and ladder.md, anew every time;
ladder-hits.txt gets one line per threshold met (step, quantity, run and flood, figure).
Exit status 0 when steps.txt was read, 2 on a usage error. All timings are QEMU guest times
on a laptop, never hardware figures.
"""
import statistics
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import host_gaps as hg  # noqa: E402
import measure_report as mr  # noqa: E402

LABEL = mr.LABEL
# The thresholds: fixed before the first run, not to be moved after seeing data.
LATE_AFTER_MS = 500
LATE_SHARE = 0.01
TICK_SPACING_US = 20_000
FORCE_AGE_US = 5_000
FORCE_SAMPLES_MIN = 190
DELAY_US = 15_000
COMMANDS_MIN = 38
GRID_MS = 5_000
GRID_WITHIN_MS = 10
SENT_SHARE_MIN = 0.98
H1_ABOVE_MS = 250
H2_ABOVE_MS = 1000
MIN_FLOODS = 2
SHOWN = 4   # a quantity met more often than this in a step gets one line in the table of ladder.md
QUANTITIES = ["ring loss", "events lateness", "tick spacing", "force age", "command delay", "mode",
              "run Failed", "flooder", "launcher and host"]


def flood_met(f):
    """{quantity: why} for the thresholds one flood's facts meet (quantities 1 to 6 and 9)."""
    met = {}
    if f["lost_ranges"] > 0:
        met["ring loss"] = f"{f['lost_entries']} entries in {f['lost_ranges']} lost range(s)"
    if f["h4_lines"] and f["h4_late"] > LATE_SHARE * f["h4_lines"]:
        met["events lateness"] = f"{f['h4_late']} of {f['h4_lines']} events lines above {LATE_AFTER_MS} ms"
    if f["tick_us"] is not None and f["tick_us"] > TICK_SPACING_US:
        met["tick spacing"] = f"{f['tick_us'] / 1000:.2f} ms"
    why = []
    if f["age_us"] is not None and f["age_us"] > FORCE_AGE_US:
        why.append(f"{f['age_us']} us")
    if not f["cut"] and f["force_samples"] < FORCE_SAMPLES_MIN:
        why.append(f"{f['force_samples']} force samples")
    if why:
        met["force age"] = ", ".join(why)
    why = []
    if f["delay_us"] is not None and f["delay_us"] > DELAY_US:
        why.append(f"{f['delay_us'] / 1000:.2f} ms")
    if not f["cut"] and f["commands"] < COMMANDS_MIN:
        why.append(f"{f['commands']} commands")
    if why:
        met["command delay"] = ", ".join(why)
    if f["off_grid"] > 0:
        met["mode"] = f"{f['off_grid']} change(s) out of ACTIVE off the grid"
    why = []
    if f["held_growth"] > 0:
        why.append(f"held grew by {f['held_growth']}")
    if f["event_failed"] or f["status_failed"]:
        why.append(f"{f['event_failed']} event and {f['status_failed']} status request FAILED")
    if f["h1_above"]:
        why.append(f"{f['h1_above']} H1 gap(s) above {H1_ABOVE_MS} ms")
    if f["h2_above"]:
        why.append(f"{f['h2_above']} H2 gap(s) above {H2_ABOVE_MS} ms")
    if why:
        met["launcher and host"] = ", ".join(why)
    return met


def ending_met(asked, ending):
    """Why a flooder's ending meets threshold 8, or None. `ending`: measure_report.flood_endings."""
    if ending["how"] == "timer":
        return "no end line (ended by its timer)"
    if ending["how"] == "stopped":
        return "an answer other than EPERM"
    if asked != "max" and ending["sent"] is not None and ending["sent"] < SENT_SHARE_MIN * int(asked) * 2:
        return f"sent {ending['sent']} of {int(asked) * 2}"
    return None


def grid_phase(times_ms):
    """The phase of the run's 5 s grid: the median of the times modulo GRID_MS. None for none."""
    return statistics.median(t % GRID_MS for t in times_ms) if times_ms else None


def off_grid(time_ms, phase):
    d = abs(time_ms % GRID_MS - phase)
    return round(min(d, GRID_MS - d)) > GRID_WITHIN_MS   # to the whole millisecond: one 10 ms tick early is within


def read_run(run_dir, tick_us, asked):
    """The facts of one run of a step: {name, verdict, reason, endings, floods: [facts], ...}."""
    run_dir = Path(run_dir)
    verdict, reason, run, host = mr.verdict_of(run_dir, tick_us)
    out = {"name": run_dir.name, "verdict": verdict, "reason": reason, "floods": [], "failed": None,
           "endings": [] if verdict == "VOID" else mr.flood_endings(run_dir), "occurrences": {},
           "host_note": None, "table_f": None, "shmem_free_kb": host.get("shmem_free_kb")}
    if verdict != "VALID":
        return out
    occ = out["occurrences"]
    exit_status = host.get("launcher_exit", "").strip()
    if exit_status not in ("", "0"):
        occ.setdefault("launcher and host", []).append(f"{run_dir.name}: launcher exit status {exit_status}")
    if host.get("stop", "").strip() == "not-clean":
        occ.setdefault("launcher and host", []).append(f"{run_dir.name}: stop not clean")
    overruns = run.flood_run.get("timer overruns")
    if overruns and not run.failed:
        occ.setdefault("tick spacing", []).extend([f"{run_dir.name}: timer overrun"] * overruns)
    try:
        gaps = hg.load_gaps(run_dir, run.loads)
    except hg.NotChecked as e:
        gaps = None
        out["host_note"] = f"{run_dir.name}: arrival on the host NOT CHECKED: {e}"

    windows = run.loads.windows
    fail = run.fail_ns
    if run.failed:
        where = "time not in the log"
        if fail is not None:
            i = max((k for k, (s, _) in enumerate(windows) if s <= fail), default=None)
            if i is None:
                where = "before the first flood"
            elif fail <= windows[i][1]:
                where = f"in flood {i + 1}, {(fail - windows[i][0]) / 1e6:.1f} ms after its start"
            else:
                where = (f"{(fail - windows[i][1]) / 1e6:.1f} ms after the end of flood {i + 1} "
                         f"({(fail - windows[i][0]) / 1e6:.1f} ms after its start)")
        out["failed"] = f"{run.failed}; {where}" + (
            f"; {overruns} timer overrun(s) in the whole run, not placed" if overruns else "")

    def before_fail(ns):
        return fail is None or ns <= fail

    def window_of(ns):
        """The number of the flood whose window (to 1000 ms after its end) holds a stamp, or None."""
        i = run.loads.index(ns)
        if i is None and run.loads.cls(ns) == "after":
            i = max(k for k, (s, _) in enumerate(windows) if s <= ns)
        return i if before_fail(ns) else None

    def largest(key):
        top = [None] * len(windows)
        for ns, value in run.stamped[key]:
            i = window_of(ns)
            if i is not None and (top[i] is None or value > top[i]):
                top[i] = value
        return top

    tick, age, delay = largest("tick_spacing"), largest("force_age"), largest("delay_all")
    sums = {name: [0] * len(windows) for name in mr.MARKED}
    changes = [(ns - run.start_ns) / 1e6 for ns, name, _ in run.marks
               if name == "changes out of ACTIVE" and before_fail(ns)]
    phase = grid_phase(changes)
    off = [0] * len(windows)
    for ns, name, amount in run.marks:
        i = window_of(ns)
        if i is None:
            continue
        sums[name][i] += amount
        if name == "changes out of ACTIVE" and off_grid((ns - run.start_ns) / 1e6, phase):
            off[i] += 1
    h = {key: [[] for _ in windows] for key in ("H1", "H2", "H4")}
    if gaps is not None:
        for key in h:
            for value, guest_ns, _ in gaps.values[key]:
                i = window_of(guest_ns)
                if i is not None:
                    h[key][i].append(value)
    for i, ((start, end), flood, row) in enumerate(zip(windows, run.loads.floods, run.per_load)):
        if fail is not None and start > fail:
            continue      # wholly after the Fail: in no figure
        out["floods"].append({
            "run": run_dir.name, "n": i + 1, "asked": asked, "sent": flood["sent"], "late": flood["late"],
            "cut": fail is not None and fail <= end,
            "lost_entries": sums["entries in lost ranges"][i], "lost_ranges": sums["lost ranges"][i],
            "h4_lines": len(h["H4"][i]), "h4_late": sum(1 for x in h["H4"][i] if x > LATE_AFTER_MS),
            "h4_ms": max(h["H4"][i], default=None),
            "tick_us": tick[i] + tick_us if tick[i] is not None else None,
            "age_us": age[i], "force_samples": row[4],
            "delay_us": delay[i], "commands": row[3],
            "off_grid": off[i],
            "held_growth": sums["growth of held"][i], "event_failed": sums["event request FAILED"][i],
            "status_failed": sums["status request FAILED"][i],
            "h1_above": sum(1 for x in h["H1"][i] if x > H1_ABOVE_MS), "h1_ms": max(h["H1"][i], default=None),
            "h2_above": sum(1 for x in h["H2"][i] if x > H2_ABOVE_MS), "h2_ms": max(h["H2"][i], default=None),
        })
    total = {k: sum(run.flood[c][k] for c in run.flood) for k in mr.FLOOD_COUNTS}
    total["bytes of the log"] = run.flood_run["bytes of the log"]
    total["bytes of status-lines.txt"] = run.flood_run["bytes of status-lines.txt"]
    total["timer overruns"] = overruns
    out["table_f"] = total
    return out


def judge_step(asked, runs):
    """The step's row from its runs' facts: counts per quantity, effects, once, figures."""
    floods = [f for r in runs for f in r["floods"]]
    hits = {q: [] for q in QUANTITIES}
    for f in floods:
        for q, why in flood_met(f).items():
            hits[q].append(f"{f['run']} flood {f['n']}: {why}")
    for r in runs:
        for q, texts in r["occurrences"].items():
            hits[q].extend(texts)
        if r["failed"]:
            hits["run Failed"].append(f"{r['name']}: {r['failed']}")
        for n, ending in enumerate(r["endings"], 1):
            why = ending_met(asked, ending)
            if why:
                hits["flooder"].append(f"{r['name']} flood {n}: {why}")
    effects = [q for q in QUANTITIES if len(hits[q]) >= (1 if q == "run Failed" else MIN_FLOODS)]
    once = [q for q in QUANTITIES if q not in effects and hits[q]]
    endings = [e for r in runs for e in r["endings"]]
    rates = sorted(e["sent"] * 1000 / e["elapsed_ms"] for e in endings if e["sent"] is not None and e["elapsed_ms"])

    def top(key):
        values = [f[key] for f in floods if f[key] is not None]
        return max(values) if values else None

    valid = [r for r in runs if r["verdict"] == "VALID"]
    sent = sum(f["sent"] for f in floods)
    lost = sum(f["lost_entries"] for f in floods)
    return {
        "asked": asked, "runs": runs, "hits": hits, "effects": effects, "once": once,
        "valid": len(valid), "attempts": len(runs), "floods": len(floods),
        "rate_min": rates[0] if rates else None, "rate_median": statistics.median(rates) if rates else None,
        "ended": {how: sum(1 for e in endings if e["how"] == how) for how in ("clock", "count", "timer", "stopped")},
        "late": sum(f["late"] for f in floods), "sent": sent, "lost": lost,
        "lost_share": 100 * lost / sent if sent else None,
        "tick_us": top("tick_us"), "age_us": top("age_us"), "delay_us": top("delay_us"), "h4_ms": top("h4_ms"),
        "h1_ms": top("h1_ms"), "h2_ms": top("h2_ms"),
        "off_grid": sum(f["off_grid"] for f in floods),
    }


def read_steps(ladder_dir, tick_us):
    """([step row or {"asked", "not_run"}], [stop lines]) from steps.txt."""
    steps, stops = [], []
    for line in (Path(ladder_dir) / "steps.txt").read_text().splitlines():
        f = line.split()
        if len(f) >= 4 and f[0] == "step" and f[2] == "ran":
            series = Path(ladder_dir).parent / f[3]
            dirs = sorted((d for d in series.iterdir() if d.is_dir() and mr.run_number(d) is not None),
                          key=mr.run_number) if series.is_dir() else []
            row = judge_step(f[1], [read_run(d, tick_us, f[1]) for d in dirs])
            row["series"] = f[3]
            steps.append(row)
        elif len(f) >= 3 and f[0] == "step" and f[2] == "not-run":
            steps.append({"asked": f[1], "not_run": " ".join(f[3:]) or "no reason written"})
        elif f and f[0] == "stop":
            stops.append(" ".join(f[1:]))
    return steps, stops


def us_ms(value):
    return "-" if value is None else f"{value / 1000:.2f}"


def num(value, digits=0):
    return "-" if value is None else f"{value:.{digits}f}"


def verdict_text(row):
    parts = [("effects: " + ", ".join(f"{q} ({len(row['hits'][q])})" for q in row["effects"]))
             if row["effects"] else "none"]
    if row["once"]:
        parts.append("once: " + ", ".join(row["once"]))
    if row["valid"] < 2:
        parts.append(f"only {row['valid']} valid run(s)")
    return "; ".join(parts)


def build_tables(steps):
    header = ["asked a second", "achieved a second, smallest / median flood", "valid runs / attempts",
              "floods in the figures", "ended by clock / count / timer / stopped", "late periods",
              "ring entries lost", "% of requests sent", "largest tick spacing ms", "largest force age us",
              "largest command delay ms", "largest events lateness ms", "changes out of ACTIVE off the grid",
              "runs Failed", "largest H1 / H2 ms", "verdict"]
    keys = ["requests sent", "requests refused", "REFUSED lines in the log", "entries Refused",
            "entries in lost ranges", "lost ranges", "lost ranges across a run change", "@status lines",
            "@events lines", "growth of held", "event request FAILED", "status request FAILED",
            "timer overruns", "bytes of the log", "bytes of status-lines.txt"]
    rows, details, totals = [], [], []
    for s in steps:
        if "not_run" in s:
            rows.append([s["asked"]] + ["-"] * (len(header) - 2) + [f"not run: {s['not_run']}"])
            continue
        e = s["ended"]
        failed = [r["failed"] for r in s["runs"] if r["failed"]]
        rows.append([s["asked"], f"{num(s['rate_min'])} / {num(s['rate_median'])}", f"{s['valid']} / {s['attempts']}",
                     str(s["floods"]), f"{e['clock']} / {e['count']} / {e['timer']} / {e['stopped']}", str(s["late"]),
                     str(s["lost"]), num(s["lost_share"], 2), us_ms(s["tick_us"]), num(s["age_us"]),
                     us_ms(s["delay_us"]), num(s["h4_ms"], 1), str(s["off_grid"]), str(len(failed)),
                     f"{num(s['h1_ms'], 1)} / {num(s['h2_ms'], 1)}", verdict_text(s)])
        for r in s["runs"]:
            if r["verdict"] != "VALID":
                details.append([s["asked"], r["name"], f"{r['verdict']}: {r['reason']}"])
            if r["host_note"]:
                details.append([s["asked"], r["name"], r["host_note"]])
        for q in QUANTITIES:
            texts = s["hits"][q]
            name = q + ("" if q in s["effects"] else " (once)")
            if len(texts) > SHOWN:      # every one of them is in ladder-hits.txt
                details.append([s["asked"], name, f"{len(texts)} times; the first {SHOWN - 1}: "
                                + "; ".join(texts[:SHOWN - 1])])
            else:
                details += [[s["asked"], name, text] for text in texts]
        f_runs = [r["table_f"] for r in s["runs"] if r["table_f"]]
        if f_runs:
            totals.append([s["asked"], str(len(f_runs))] + [str(sum(t[k] or 0 for t in f_runs)) for k in keys])
    tables = [(f"Ladder: per step. {LABEL}. Figures are of the floods' windows (a flood and the 1000 ms after "
               "it) of the VALID runs, up to a run's Fail; the achieved rate and the endings are of every flooder "
               "of the VALID and REFUSED runs", header, rows)]
    if details:
        tables.append((f"Ladder: every threshold met, and every run not VALID. {LABEL}",
                       ["asked a second", "quantity or run", "what"], details))
    if totals:
        tables.append((f"Ladder: table F totals per step, whole runs of the VALID runs. {LABEL}; counts and bytes",
                       ["asked a second", "valid runs"] + keys, totals))
    return tables


def first_rates(steps):
    """Lines: per quantity and overall, the lowest step with the effect, and higher steps without."""
    ran = [s for s in steps if "not_run" not in s]
    lines = []
    for q in QUANTITIES + ["any"]:
        has = [bool(s["effects"]) if q == "any" else q in s["effects"] for s in ran]
        name = "overall (any quantity)" if q == "any" else q
        if True not in has:
            lines.append(f"  {name}: no step with an effect")
            continue
        k = has.index(True)
        without = [s["asked"] for s, h in zip(ran[k + 1:], has[k + 1:]) if not h]
        lines.append(f"  {name}: first at {ran[k]['asked']}"
                     + (f"; not at the higher step(s) {', '.join(without)}" if without else ""))
    return lines


def main(argv):
    if len(argv) != 2 or not (Path(argv[1]) / "steps.txt").is_file():
        print("usage: flood_ladder.py <ladder dir>   (with steps.txt of qnx/flood-ladder.sh)", file=sys.stderr)
        return 2
    ladder = Path(argv[1])
    steps, stops = read_steps(ladder, mr.default_tick_ms() * 1000)
    tables = build_tables(steps)
    summary = [f"ladder: {len(steps)} step(s), {sum(1 for s in steps if 'not_run' not in s)} run. {LABEL}; the "
               "thresholds were fixed before the first run; no limit is chosen here.",
               f"An effect: a threshold met in at least {MIN_FLOODS} of a step's floods; a Failed run at once.",
               "First rate with an effect:"] + first_rates(steps)
    summary += [f"ladder stopped: {text}" for text in stops]
    header = [x for x in (ladder / "steps.txt").read_text().splitlines() if x.startswith("#")]
    text = "\n".join(header + [""] if header else []) + "\n".join(mr.table_text(*t) for t in tables) \
        + "\n" + "\n".join(summary) + "\n"
    (ladder / "ladder.txt").write_text(text)
    (ladder / "ladder-hits.txt").write_text("".join(
        f"{s['asked']}\t{q}\t{hit}\n" for s in steps if "not_run" not in s for q in QUANTITIES for hit in s["hits"][q]))
    md = [f"Every figure: {LABEL}.", ""] + [line.lstrip("# ") + "  " for line in header] + [""]
    md += [mr.table_md(*t) for t in tables] + summary
    (ladder / "ladder.md").write_text("\n".join(md) + "\n")
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
