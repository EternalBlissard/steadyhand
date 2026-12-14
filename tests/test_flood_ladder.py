"""flood_ladder.py without QNX: both forms of the flooder's lines, the count end, every
threshold met in 0, 1 and 2 floods, a Failed run, a REFUSED run with a flooder ended by its
timer, a step that was not run, and the first rate with an effect."""
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import flood_ladder as fl  # noqa: E402
import measure_report as mr  # noqa: E402
from test_measure_report import (START_NS, flood_lines, loaded_run, refused_line,  # noqa: E402
                                 write_flooded)

SCRIPT = Path(__file__).resolve().parent / "flood_ladder.py"


def asked_lines(asked, sent=3, count_bound=0, start_us=30000, end_us=50000, pid=88):
    start, end = flood_lines(start_us, end_us, pid=pid, eperm=sent, late=0)
    return [f"{start} asked {asked}", f"{end} asked {asked} countBound {count_bound}"]


def test_both_forms_of_the_flooders_lines_are_read(tmp_path):
    old = mr.load_run(write_flooded(loaded_run(), tmp_path / "a"), 10000).loads.floods[0]
    assert (old["asked"], old["count_bound"], old["sent"], old["elapsed_ms"]) == (None, False, 3, 20)
    new = mr.load_run(write_flooded(loaded_run(), tmp_path / "b", lines=asked_lines("16000")), 10000).loads.floods[0]
    assert (new["asked"], new["count_bound"], new["sent"]) == ("16000", False, 3)
    top = mr.load_run(write_flooded(loaded_run(), tmp_path / "c", lines=asked_lines("max", count_bound=1)), 10000)
    assert (top.loads.floods[0]["asked"], top.loads.floods[0]["count_bound"]) == ("max", True)
    # The window is the same whatever the form.
    assert top.loads.windows == [(START_NS + 30_000_000, START_NS + 50_000_000)]
    # A start and an end line that name different rates are not one flood's.
    mixed = [asked_lines("500")[0], asked_lines("1000")[1]]
    v, reason, _, _ = mr.verdict_of(write_flooded(loaded_run(), tmp_path / "d", lines=mixed), 10000)
    assert v == "REFUSED" and "asked 500" in reason
    # Half of a form is no line of the flooder.
    v, reason, _, _ = mr.verdict_of(write_flooded(loaded_run(), tmp_path / "e",
                                                  lines=[asked_lines("500")[0], asked_lines("500")[1] + " x"]), 10000)
    assert v == "REFUSED"


def test_how_a_flooder_ended(tmp_path):
    d = write_flooded(loaded_run(), tmp_path / "a", lines=(
        asked_lines("max", sent=3, count_bound=1, pid=1) + asked_lines("max", sent=3, pid=2)
        + [asked_lines("max", pid=3)[0]]
        + [asked_lines("max", pid=4)[0], "event-flood stopped pid 4 sent 2 eperm 1 other 1: a reply, status 0"]
        + flood_lines(pid=5)))
    assert [(e["pid"], e["how"], e["asked"]) for e in mr.flood_endings(d)] == [
        ("1", "count", "max"), ("2", "clock", "max"), ("3", "timer", "max"), ("4", "stopped", "max"),
        ("5", "clock", None)]
    assert fl.ending_met("max", {"how": "count", "sent": 100000}) is None       # max: no threshold on the count
    assert fl.ending_met("max", {"how": "timer", "sent": None}) == "no end line (ended by its timer)"
    assert fl.ending_met("500", {"how": "stopped", "sent": None}) == "an answer other than EPERM"
    assert fl.ending_met("500", {"how": "clock", "sent": 980}) is None           # 98% of 1000
    assert fl.ending_met("500", {"how": "clock", "sent": 979}) == "sent 979 of 1000"


def quiet(run="run1", n=1, **change):
    """One flood's facts with no threshold met; every figure at its threshold."""
    f = {"run": run, "n": n, "asked": "2000", "sent": 4000, "late": 0, "cut": False,
         "lost_entries": 0, "lost_ranges": 0, "h4_lines": 200, "h4_late": 2, "h4_ms": 700.0,
         "tick_us": 20000, "age_us": 5000, "force_samples": 190, "delay_us": 15000, "commands": 38,
         "off_grid": 0, "held_growth": 0, "event_failed": 0, "status_failed": 0,
         "h1_above": 0, "h1_ms": 250.0, "h2_above": 0, "h2_ms": 1000.0}
    f.update(change)
    return f


def run_of(floods, name="run1", verdict="VALID", failed=None, endings=None, occurrences=None, reason=""):
    return {"name": name, "verdict": verdict, "reason": reason, "floods": floods, "failed": failed,
            "endings": [{"pid": "1", "asked": "2000", "how": "clock", "sent": 4000, "elapsed_ms": 1990}
                        for _ in floods] if endings is None else endings,
            "occurrences": occurrences or {}, "host_note": None, "table_f": None, "shmem_free_kb": None}


EACH = [  # (quantity, the change of one flood's facts that meets its threshold)
    ("ring loss", {"lost_ranges": 1, "lost_entries": 4}),
    ("events lateness", {"h4_late": 3}),                 # more than 1% of 200
    ("tick spacing", {"tick_us": 20001}),
    ("force age", {"age_us": 5001}),
    ("force age", {"force_samples": 189}),
    ("command delay", {"delay_us": 15001}),
    ("command delay", {"commands": 37}),
    ("mode", {"off_grid": 1}),
    ("launcher and host", {"held_growth": 1}),
    ("launcher and host", {"event_failed": 1}),
    ("launcher and host", {"status_failed": 1}),
    ("launcher and host", {"h1_above": 1}),
    ("launcher and host", {"h2_above": 1}),
]


def test_every_threshold_met_in_no_flood_in_one_and_in_two():
    assert fl.flood_met(quiet()) == {}
    none = fl.judge_step("2000", [run_of([quiet(n=1), quiet(n=2)]), run_of([quiet("run2")], "run2")])
    assert none["effects"] == [] and none["once"] == [] and fl.verdict_text(none) == "none"
    for quantity, change in EACH:
        assert list(fl.flood_met(quiet(**change))) == [quantity], change
        one = fl.judge_step("2000", [run_of([quiet(n=1, **change), quiet(n=2)]), run_of([quiet("run2")], "run2")])
        assert (one["effects"], one["once"]) == ([], [quantity]), change
        assert fl.verdict_text(one) == f"none; once: {quantity}"
        # Two floods, in two runs of the step.
        two = fl.judge_step("2000", [run_of([quiet(n=1, **change), quiet(n=2)]),
                                     run_of([quiet("run2", **change)], "run2")])
        assert (two["effects"], two["once"]) == ([quantity], []), change
        assert fl.verdict_text(two) == f"effects: {quantity} (2)"


def test_the_flooder_threshold_and_the_occurrences_counted_per_run():
    short = {"pid": "1", "asked": "2000", "how": "clock", "sent": 3919, "elapsed_ms": 1990}
    timer = {"pid": "2", "asked": "2000", "how": "timer", "sent": None, "elapsed_ms": None}
    one = fl.judge_step("2000", [run_of([quiet()], endings=[short])])
    assert (one["effects"], one["once"]) == ([], ["flooder"])
    # A REFUSED run is in no figure; how its flooders ended still counts.
    two = fl.judge_step("2000", [run_of([quiet()], endings=[short]),
                                 run_of([], "run2", "REFUSED", endings=[timer], reason="no end line")])
    assert two["effects"] == ["flooder"] and (two["valid"], two["attempts"], two["floods"]) == (1, 2, 1)
    assert two["ended"] == {"clock": 1, "count": 0, "timer": 1, "stopped": 0}
    assert "only 1 valid run(s)" in fl.verdict_text(two)
    # Timer overruns and the launcher's exit are known per run only: each is one occurrence.
    run = run_of([quiet()], occurrences={"tick spacing": ["run1: timer overrun"] * 2,
                                         "launcher and host": ["run1: launcher exit status 1"]})
    row = fl.judge_step("2000", [run])
    assert (row["effects"], row["once"]) == (["tick spacing"], ["launcher and host"])
    # The achieved rate: requests sent over the flood's own elapsed time.
    assert round(one["rate_min"]) == round(3919 * 1000 / 1990)


def test_a_failed_run_counts_at_once_and_a_cut_flood_is_not_judged_by_its_counts():
    cut = quiet(cut=True, force_samples=40, commands=8)
    assert fl.flood_met(cut) == {}
    row = fl.judge_step("max", [run_of([cut], failed="run 1: force too old; in flood 1, 400.0 ms after its start")])
    assert row["effects"] == ["run Failed"] and row["hits"]["run Failed"] == [
        "run1: run 1: force too old; in flood 1, 400.0 ms after its start"]


def test_the_grid_of_the_changes_out_of_active():
    phase = fl.grid_phase([5139.1, 10139.1, 15129.1, 20139.2])
    assert abs(phase - 139.1) < 1e-6
    assert not fl.off_grid(25129.1, phase)       # one tick early: 10.0 ms off, within
    assert fl.off_grid(25128.0, phase)           # 11.1 ms off
    assert fl.off_grid(27000.0, phase)
    assert not fl.off_grid(4999.0 + 5000, fl.grid_phase([1.0]))   # across the wrap of the 5 s
    assert fl.grid_phase([]) is None


def flooded(tmp_path, name, lines, refused_at=(31, 32, 49), extra_log=(), exit_status="0"):
    """A run directory of a step: the small flooded run of test_measure_report.py plus the host's files."""
    d = write_flooded(loaded_run(), tmp_path / name, lines=lines, refused_at=refused_at, name="evf1",
                      extra_log=extra_log)
    with open(d / "host.txt", "a") as f:
        f.write(f"flood_rate 500\nshmem_free_kb 800000\nstop_host_ns 9000000000\nlauncher_exit {exit_status}\n")
    return d


def test_one_runs_facts_from_its_records(tmp_path):
    d = flooded(tmp_path, "run1", asked_lines("500"))
    r = fl.read_run(d, 10000, "500")
    assert r["verdict"] == "VALID" and r["failed"] is None and r["shmem_free_kb"] == "800000"
    assert r["host_note"].startswith("run1: arrival on the host NOT CHECKED")   # no stamps in this made-up run
    (f,) = r["floods"]
    # The window: the flood (30 to 50 ms) and the 1000 ms after it. The lost range of 5 entries
    # (41 ms) and the one across a run change (61 ms) are both in it; held grew by 2 at 36 ms
    # and by 3 at 2000 ms, outside.
    assert (f["lost_ranges"], f["lost_entries"], f["held_growth"]) == (2, 5, 2)
    assert (f["event_failed"], f["status_failed"]) == (1, 1)
    assert (f["age_us"], f["tick_us"], f["delay_us"]) == (800, 25000, 19050.0)   # the delay that ends 20 ms after the flood
    assert (f["force_samples"], f["commands"], f["sent"], f["cut"]) == (2, 1, 3, False)
    # The one change out of ACTIVE (40 ms) is the run's grid itself.
    assert f["off_grid"] == 0
    met = fl.flood_met(f)
    assert set(met) == {"ring loss", "tick spacing", "force age", "command delay", "launcher and host"}
    assert r["table_f"]["requests sent"] == 3 and r["table_f"]["timer overruns"] == 4
    assert len(r["occurrences"]["tick spacing"]) == 4   # the closing count of timer overruns
    # A launcher that did not end with 0 is one occurrence of the run.
    r = fl.read_run(flooded(tmp_path, "run2", asked_lines("500"), exit_status="255"), 10000, "500")
    assert r["occurrences"]["launcher and host"] == ["run2: launcher exit status 255"]


def test_no_figure_from_after_the_fail(tmp_path):
    fail = "supervisor     45.000 ms  RUN 1 FAILED: force sample too old. Commands disabled until restart."
    r = fl.read_run(flooded(tmp_path, "run1", asked_lines("max"), extra_log=[fail]), 10000, "max")
    assert r["failed"] == ("run 1: force sample too old; in flood 1, 15.0 ms after its start; "
                           "4 timer overrun(s) in the whole run, not placed")
    assert "tick spacing" not in r["occurrences"]
    (f,) = r["floods"]
    # Up to 45 ms: the force input at 30 ms (age 500), not those at 50 ms and later; the lost
    # range at 41 ms, not the one at 61 ms; no count of samples is judged.
    assert f["cut"] and (f["age_us"], f["lost_ranges"], f["status_failed"]) == (500, 1, 0)
    assert "force age" not in fl.flood_met(f)
    # A Fail before the flood: the flood is in no figure, the run is still an effect.
    early = "supervisor     20.000 ms  RUN 1 FAILED: force sample too old. Commands disabled until restart."
    r = fl.read_run(flooded(tmp_path, "run2", asked_lines("max"), extra_log=[early]), 10000, "max")
    assert r["floods"] == [] and "; before the first flood" in r["failed"]
    assert fl.judge_step("max", [r])["effects"] == ["run Failed"]
    late = "supervisor    950.000 ms  RUN 1 FAILED: force sample too old. Commands disabled until restart."
    r = fl.read_run(flooded(tmp_path, "run3", asked_lines("max"), extra_log=[late]), 10000, "max")
    assert "900.0 ms after the end of flood 1 (920.0 ms after its start)" in r["failed"]
    assert not r["floods"][0]["cut"]


def test_the_ladder_from_steps_txt(tmp_path):
    flooded(tmp_path / "events-500", "run1", asked_lines("500"))
    flooded(tmp_path / "events-500", "run2", asked_lines("500"))
    # 1000: one run REFUSED because its flooder printed no end line, one run VOID.
    flooded(tmp_path / "events-1000", "run1", [asked_lines("1000")[0]])
    d = flooded(tmp_path / "events-1000", "run2", asked_lines("1000"))
    (d / "host.txt").write_text((d / "host.txt").read_text().replace("          87 ", "         900 "))
    ladder = tmp_path / "ladder"
    ladder.mkdir()
    (ladder / "steps.txt").write_text(
        "# steadyhand flood ladder: steps 500 1000 2000 max\n"
        "step 500 ran events-500 exit 0\n# leftover check after step 500: none (ssh status 1)\n"
        "step 1000 ran events-1000 exit 1\n"
        "stop rule (a): step 1000 ended short of its valid runs with a VOID run (host memory)\n"
        "step 2000 not-run rule (a): step 1000 ended short of its valid runs with a VOID run (host memory)\n"
        "step max not-run rule (a): step 1000 ended short of its valid runs with a VOID run (host memory)\n")
    r = subprocess.run([sys.executable, str(SCRIPT), str(ladder)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    md = (ladder / "ladder.md").read_text()
    assert (ladder / "ladder.txt").read_text() == r.stdout
    rows = [line for line in md.splitlines() if line.startswith("| ") and "asked a second" not in line]
    step = {line.split(" | ")[0].lstrip("| "): line for line in rows[:4]}
    assert list(step) == ["500", "1000", "2000", "max"]
    assert "| 2 / 2 | 2 | 2 / 0 / 0 / 0 |" in step["500"]
    assert "effects: ring loss (2), tick spacing (10), force age (2), command delay (2), flooder (2), launcher and host (2) |" in step["500"]
    # 1000: no valid run; the flooder that printed no end line is the one thing counted.
    assert "| 0 / 2 | 0 | 0 / 0 / 1 / 0 |" in step["1000"]
    assert "none; once: flooder; only 0 valid run(s) |" in step["1000"]
    assert step["2000"].endswith("| not run: rule (a): step 1000 ended short of its valid runs with a VOID run (host memory) |")
    assert "| 1000 | run1 | REFUSED: the start line of flood pid 88 has no end line |" in md
    assert "| 1000 | run2 | VOID: swap used 900 MB before the run (limit 500); swap used 900 MB after the run (limit 500) |" in md
    assert "  ring loss: first at 500; not at the higher step(s) 1000" in md
    assert "  run Failed: no step with an effect" in md
    assert "  overall (any quantity): first at 500; not at the higher step(s) 1000" in md
    assert "ladder stopped: rule (a): step 1000 ended short" in md
    assert "| 500 | 2 | 6 | 6 | 6 |" in md      # table F totals: requests sent, refused, REFUSED lines
    # Usage.
    r = subprocess.run([sys.executable, str(SCRIPT), str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 2 and "usage" in r.stderr
