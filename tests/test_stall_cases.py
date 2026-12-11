"""stall_cases.py without QNX: the event rule and its merge, every class and its exposure,
every verdict word and the cases the rules leave undecided, a VOID run, a REFUSED run, a
folder that is no run, a run of the starvation series, the tables and the two commands; and
--host-probe: the log's five line kinds, an event's host window, every host word and the edges
of what an S and a Q line cover, a second P line, the probe's lines by class, a series from
its files."""
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import measure_report as mr  # noqa: E402
import stall_cases as sc  # noqa: E402
from test_measure_report import GOOD_MEM, START_NS, Made, flood_lines, load_lines, refused_line  # noqa: E402

SCRIPT = Path(__file__).resolve().parent / "stall_cases.py"
MS = 1_000_000


def at(ms):
    return START_NS + int(ms * MS)


def every(first_ms, last_ms, step_ms=10, skip=None):
    """Stamps every step from first to last; none strictly inside the open interval `skip`."""
    out, ms = [], first_ms
    while ms <= last_ms:
        if skip is None or not skip[0] < ms < skip[1]:
            out.append(at(ms))
        ms += step_ms
    return out


def streams(ticks=None, samples=None, commands=(), refused=(), launcher=(), windows=(), telemetry=(),
            loads=None, replies=None):
    s = sc.Streams()
    s.start = START_NS
    s.ticks = [every(3005, 5005)] if ticks is None else [ticks]
    s.samples = every(3001, 5001) if samples is None else samples
    s.replies = [x + 50_000 for x in s.samples] if replies is None else replies
    s.force = list(s.samples)
    s.commands, s.refused, s.launcher = sorted(commands), sorted(refused), sorted(launcher)
    s.windows, s.telemetry, s.loads = list(windows), list(telemetry), loads
    return s


def one_event(s):
    events = sc.find_events(s.ticks, s.samples)
    assert len(events) == 1
    return sc.judge(events[0], s)


def test_an_event_is_a_spacing_above_20_ms_and_stamps_within_500_ms_are_one():
    assert sc.find_events([[at(0), at(20), at(30)]], [at(1), at(11), at(21)]) == []     # exactly 20 ms: none
    one = sc.find_events([[at(0), at(20.001), at(30)]], [])
    assert [(e["time"], e["gaps"]) for e in one] == [(at(20.001), [(at(0), at(20.001), "ticks")])]
    # A second gap ending 500 ms after the first's end joins it; one ending 500.001 ms after does not.
    ticks = [at(0), at(25)] + every(35, 495)
    assert len(sc.find_events([ticks + [at(525)]], [])) == 1
    apart = sc.find_events([ticks + [at(525.001), at(535)]], [])
    assert [e["time"] for e in apart] == [at(25), at(525.001)]
    # Ticks and samples together make one event; its time is the first gap's ending stamp.
    both = sc.find_events([[at(0), at(30)]], [at(1), at(26), at(36)] + every(46, 396) + [at(430)])
    assert len(both) == 1 and both[0]["time"] == at(26) and len(both[0]["gaps"]) == 3
    # A spacing across two runs of the supervisor is no tick spacing.
    assert sc.find_events([[at(0), at(10)], [at(100), at(110)]], []) == []


def test_every_class_and_its_exposure():
    flood = mr.Loads([(at(3000), at(5000))], "flood")
    load = mr.Loads([(at(3000), at(5000))], "load")
    for loads, kind in ((flood, "flood"), (load, "load")):
        assert sc.class_of(at(2000), START_NS, loads) == sc.FIRST                # the 2 s after the start
        assert sc.class_of(at(2000.001), START_NS, loads) == f"{kind} between"
        assert sc.class_of(at(3000), START_NS, loads) == f"{kind} in"
        assert sc.class_of(at(5000), START_NS, loads) == f"{kind} in"
        assert sc.class_of(at(5000.001), START_NS, loads) == f"{kind} after"
        assert sc.class_of(at(6000), START_NS, loads) == f"{kind} after"
        assert sc.class_of(at(6000.001), START_NS, loads) == f"{kind} between"
        seconds = sc.exposure(at(500), at(9000), START_NS, loads)
        assert {k: round(v, 3) for k, v in seconds.items()} == {
            sc.FIRST: 1.5, f"{kind} between": 4.0, f"{kind} in": 2.0, f"{kind} after": 1.0}
    assert sc.class_of(at(2500), START_NS, None) == sc.UNSTRESSED
    assert sc.exposure(at(0), at(3000), START_NS, None) == {sc.FIRST: 2.0, sc.UNSTRESSED: 1.0}
    # A window inside the first 2 s is still the first 2 s.
    early = mr.Loads([(at(1000), at(1500))], "flood")
    assert sc.class_of(at(1200), START_NS, early) == sc.FIRST
    assert {v for _, v in sc.CLASS_TEXT} >= {"in a flood", "between loads"} and len(sc.CLASS_TEXT) == 8


def test_one_process_one_stream_pauses_the_other_goes_on():
    late_samples = one_event(streams(samples=every(3001, 5001, skip=(4001, 4031))))
    assert late_samples["verdict"] == "one process" and "samples paused, ticks went on" in late_samples["why"]
    assert round(late_samples["samples_ms"], 3) == 30.0 and late_samples["ticks_ms"] is None
    late_ticks = one_event(streams(ticks=every(3005, 5005, skip=(4005, 4035))))
    assert late_ticks["verdict"] == "one process" and "ticks paused, samples went on" in late_ticks["why"]
    # The other stream 15 ms apart over the gap still went on; 15.001 ms did neither.
    edge = [x for x in every(3005, 5005) if x != at(4015)] + [at(4020)]
    assert one_event(streams(ticks=sorted(edge), samples=every(3001, 5001, skip=(4001, 4031))))["verdict"] == "one process"
    over = [x for x in every(3005, 5005) if x != at(4015)] + [at(4020.001)]
    undecided = one_event(streams(ticks=sorted(over), samples=every(3001, 5001, skip=(4001, 4031))))
    assert undecided["verdict"] == "not decided" and "neither paused nor on time" in undecided["why"]


def paused(**more):
    """Ticks stop from 4005 to 4045 and samples from 4001 to 4041: the shared pause is 4005 to 4041."""
    return streams(ticks=every(3005, 5005, skip=(4005, 4045)), samples=every(3001, 5001, skip=(4001, 4041)), **more)


def test_one_cpu_something_is_handled_inside_the_shared_pause():
    for name in ("commands", "refused", "launcher"):
        e = one_event(paused(**{name: [at(4025)]}))
        assert e["verdict"] == "one CPU" and e["common"] == (at(4005), at(4041)), name
    # Inside starts 10 ms after the pause's start and ends 1 ms before its end.
    assert one_event(paused(commands=[at(4015)]))["verdict"] == "one CPU"
    assert one_event(paused(commands=[at(4014.999)]))["verdict"] == "not decided"
    assert one_event(paused(refused=[at(4040)]))["verdict"] == "one CPU"
    assert one_event(paused(refused=[at(4040.001)]))["verdict"] == "not decided"
    # A launcher line needs 5 ms more at each edge.
    assert one_event(paused(launcher=[at(4019)]))["verdict"] == "not decided"
    assert one_event(paused(launcher=[at(4020)]))["verdict"] == "one CPU"
    assert one_event(paused(launcher=[at(4036)]))["verdict"] == "not decided"
    counts = one_event(paused(commands=[at(4025)], refused=[at(4026), at(4027)]))["inside"]
    assert counts == {"commands": 1, "REFUSED lines": 2, "launcher lines": 0}


def test_whole_guest_needs_the_late_window_and_the_arrival_gap():
    nothing = one_event(paused())
    assert nothing["verdict"] == "not decided" and "nothing of CPU 1 has a stamp of its own" in nothing["why"]
    assert nothing["quiet"] == (at(4005), at(4041))
    late = one_event(paused(commands=[at(4042)], windows=[(at(4042), 5000)]))
    assert late["verdict"] == "whole guest" and late["age_us"] == 5000
    assert one_event(paused(commands=[at(4042)], windows=[(at(4042), 4999)]))["verdict"] == "not decided"
    # The window's command must be stamped from the pause's start to 100 ms after the event's last gap (4045).
    assert one_event(paused(commands=[at(4145)], windows=[(at(4145), 9000)]))["verdict"] == "whole guest"
    assert one_event(paused(commands=[at(4145.001)], windows=[(at(4145.001), 9000)]))["verdict"] == "not decided"
    assert one_event(paused(commands=[at(4004)], windows=[(at(4004), 9000)]))["verdict"] == "not decided"
    # The oldest of several counts.
    assert one_event(paused(commands=[at(4042), at(4092)], windows=[(at(4042), 60), (at(4092), 7000)]))["age_us"] == 7000
    # With host stamps the arrival must pause too: a gap of at least the pause less 5 ms.
    lines = [(at(9000 + t), at(t)) for t in (3981, 4001, 4041, 4061)]
    with_host = one_event(paused(commands=[at(4042)], windows=[(at(4042), 5000)], telemetry=lines))
    assert with_host["verdict"] == "whole guest" and round(with_host["arrival_ms"], 3) == 40.0
    early = [(at(9000 + 3981), at(3981)), (at(9000 + 4001), at(4001)), (at(9000 + 4031.9), at(4041))]
    assert one_event(paused(commands=[at(4042)], windows=[(at(4042), 5000)], telemetry=early))["verdict"] == "not decided"


def test_a_pause_of_hand_sim_that_waits_for_the_supervisor_is_not_its_own():
    s = paused(commands=[at(4025)])
    k = s.samples.index(at(4001))
    s.replies[k] = at(4040)                 # the reply to the last sample came 39 ms later, in the pause
    e = one_event(s)
    assert e["verdict"] == "not decided" and "waited 39.00 ms" in e["why"]
    s.replies[k] = at(4005.9)               # 4.9 ms: not waiting
    assert one_event(s)["verdict"] == "one CPU"


def test_pauses_at_different_times_and_the_offset_step():
    s = streams(ticks=every(3005, 5005, skip=(4005, 4035)), samples=every(3001, 5001, skip=(4201, 4231)))
    e = one_event(s)
    assert e["verdict"] == "not decided" and e["why"] == "ticks and samples paused, at different times"
    lines = [(at(100 + t), at(t)) for t in (3900, 3950, 4000)] + [(at(130 + t), at(t)) for t in (4050, 4100)]
    assert sc.offset_step(lines, at(4005), at(4041)) == (100.0, 130.0)
    assert sc.offset_step(lines, at(1000), at(1100)) == (None, None)
    assert sc.arrival_gap(lines, at(4005), at(4041)) == 80.0
    assert sc.arrival_gap(lines, at(1000), at(1100)) is None


def steady(made, last_ms, skip_ticks=None, skip_samples=None, command_at=(13,)):
    """Force inputs every 10 ms from 1 ms (age 0, so that is the sample's stamp too) and ticks
    from 5 ms, up to last_ms; a command with a fresh window at each of command_at (a run's
    records need one)."""
    seq, n, first = 0, 0, True
    for ms in range(0, last_ms, 10):
        if skip_samples is None or not skip_samples[0] < ms + 1 < skip_samples[1]:
            seq += 1
            made.force((ms + 1) * 1000, seq, age=0, reset=first)
            first = False
        for c in command_at:
            if ms + 1 < c < ms + 5:
                n += 1
                made.command(int(c * 1000), n, last_hop=3 + n, age=60)
        if skip_ticks is None or not skip_ticks[0] < ms + 5 < skip_ticks[1]:
            made.tick((ms + 5) * 1000)
    return made


def test_a_run_from_its_files_flood_classes_refused_lines_and_the_command_inside(tmp_path):
    made = steady(Made(), 6010, skip_ticks=(4005, 4045), skip_samples=(4001, 4041), command_at=(4024,))
    made.log = (["launcher        1 ms  spawn supervisor pid 5: -o /dev/shmem/evf1"]
                + [refused_line(ms) for ms in (3100, 3101)])
    made.write(tmp_path / "run1", name="evf1", swap_limit=1000)
    (tmp_path / "run1" / "evf1.evflood").write_text(
        "".join(x + "\n" for x in flood_lines(3_000_000, 5_000_000, eperm=2)))
    (tmp_path / "run1" / "status-lines.txt").write_text('@status {"v":1,"ms":4030}\nnot a line\n')
    kind, run = sc.examine(tmp_path / "run1", 10000)
    assert kind == "counted" and run.kind == "flood" and run.windows == 1
    [e] = run.events
    assert e["class"] == "flood in" and e["verdict"] == "one CPU"
    assert e["inside"] == {"commands": 1, "REFUSED lines": 0, "launcher lines": 1}   # 4030 ms less the 1 ms of the spawn line
    assert not e["began_before"]
    assert {k: round(v, 2) for k, v in run.exposure.items()} == {
        sc.FIRST: 2.0, "flood between": 1.0, "flood in": 2.0, "flood after": 1.0}
    assert run.clock is None and run.failed is None


def test_an_event_that_began_before_a_window_and_a_failed_run(tmp_path):
    made = steady(Made(), 6000, skip_samples=(2981, 3011))
    made.log = ["supervisor   5000.000 ms  RUN 1 FAILED: force too old."] + load_lines(3_000_000, 5_000_000)
    made.write(tmp_path / "run1", name="load1")
    with open(tmp_path / "run1" / "host.txt", "a") as f:
        f.write("loads 1\n")
    kind, run = sc.examine(tmp_path / "run1", 10000)
    [e] = run.events
    assert kind == "counted" and e["class"] == "load in" and e["began_before"] and e["verdict"] == "one process"
    assert run.failed == "RUN 1 FAILED: force too old."


def test_void_refused_not_a_run_and_a_run_of_the_starvation_series(tmp_path):
    swap = (GOOD_MEM[0], "Swap:           2048         501        1547")
    steady(Made(), 3000, skip_ticks=(2505, 2545)).write(tmp_path / "s" / "run1", mem=swap)      # VOID, with a gap
    steady(Made(), 3010, skip_ticks=(2505, 2545)).write(tmp_path / "s" / "run2")                # counted
    broken = steady(Made(), 3000).write(tmp_path / "s" / "run3")
    (broken / "base1.times").write_text((broken / "base1.times").read_text() + "INCOMPLETE\n")
    (tmp_path / "s" / "run4").mkdir()                                                           # no run
    (tmp_path / "s" / "runs").mkdir()                                                           # not named run<N>
    starve = steady(Made(), 3000)
    starve.log = []
    starve.write(tmp_path / "starve" / "b" / "run10", name="starve-emg-b")
    (tmp_path / "starve" / "b" / "run10" / "starve-emg-b.log").unlink()
    start, end = load_lines(2_100_000, 2_600_000)
    (tmp_path / "starve" / "b" / "run10" / "run.log").write_text(
        f"launcher        1 ms  spawn supervisor pid 5\n{start}\n{end}\nscenario   PASS  the load ran  [{start} | {end}]\n")

    folders = sc.run_folders(tmp_path)
    assert [str(p.relative_to(tmp_path)) for p in folders] == ["s/run1", "s/run2", "s/run3", "s/run4", "starve/b/run10"]
    results = [(p,) + sc.examine(p, 10000) for p in folders]
    assert [k for _, k, _ in results] == ["VOID", "counted", "REFUSED", "not a run", "counted"]
    assert "swap used 501 MB" in results[0][2] and "INCOMPLETE" in results[2][2]
    assert results[4][2].kind == "load" and round(results[4][2].exposure["load in"], 3) == 0.5

    tables = dict((title.split(" (")[0], rows) for title, _, rows in sc.build_tables(tmp_path, results))
    assert [row[1] for row in tables["Run folders"]] == ["VOID", "counted", "REFUSED", "not a run", "counted"]
    by_class = {row[0]: row for row in tables["Events by class"]}
    # The VOID run's gap is in no rate: one event, from run2, in 1.005 s of unstressed time.
    assert by_class["unstressed (no flood, no load)"][1:5] == [1, 1, "1.0", f"{60 / 1.005:.2f}"]
    assert by_class["all classes"][1:3] == [2, 1]
    assert by_class["in a load"][1:4] == [1, 0, "0.5"] and by_class["in a flood"][1:5] == [0, 0, "0.0", "-"]
    assert [row[0] for row in tables["Events by series folder"]] == ["s", "starve/b"]
    assert [(row[0], row[-2]) for row in tables["Every event"]] == [("s/run2", "one process")]


def test_the_two_commands_their_files_and_exit_status(tmp_path):
    made = steady(Made(), 3000, skip_ticks=(2505, 2545), skip_samples=(2501, 2541), command_at=(2524,))
    run = made.write(tmp_path / "m" / "base" / "run1")
    done = subprocess.run([sys.executable, str(SCRIPT), str(tmp_path / "m")], capture_output=True, text=True)
    assert done.returncode == 0 and "base/run1" in done.stdout and "one CPU" in done.stdout
    assert (tmp_path / "m" / "stalls" / "stalls.txt").read_text() == done.stdout
    assert "| base/run1 |" in (tmp_path / "m" / "stalls" / "stalls.md").read_text()
    around = subprocess.run([sys.executable, str(SCRIPT), "--around", str(run), "2.5"], capture_output=True, text=True)
    assert around.returncode == 0 and "verdict one CPU" in around.stdout and "supervisor ticks" in around.stdout
    (tmp_path / "empty" / "run1").mkdir(parents=True)
    assert subprocess.run([sys.executable, str(SCRIPT), str(tmp_path / "empty")], capture_output=True).returncode == 1
    assert subprocess.run([sys.executable, str(SCRIPT)], capture_output=True).returncode == 2
    assert subprocess.run([sys.executable, str(SCRIPT), str(tmp_path / "nothing-here")], capture_output=True).returncode == 2


# ---------------------------------------------------------------------------------------
# --host-probe

OFFSET = 7_000_000_000_000      # host clock minus guest clock in these runs
SEC = 1_000_000_000


def host(ms):
    return at(ms) + OFFSET


def lines_every(first_ms, last_ms, step_ms=20, skip=None):
    """Telemetry as Streams has it, [(arrival ns, tNs)]; arrival is tNs plus OFFSET."""
    return [(t + OFFSET, t) for t in every(first_ms, last_ms, step_ms, skip)]


def probe(tmp_path, *lines):
    (tmp_path / "probe.log").write_text("".join(line + "\n" for line in lines))
    return sc.read_probe(tmp_path / "probe.log")


# paused(): the event runs from 4001 (the first gap's start) to 4045 (the last gap's end). With a
# telemetry line every 20 ms from 3000 its host window is 4000 - 60 to 4060 + 60 on the host clock.
LO, HI = host(3940), host(4120)
P_EARLY = f"P {host(0)} 77"


def word(tmp_path, *lines, telemetry=None):
    s = paused(telemetry=lines_every(3000, 5000) if telemetry is None else telemetry)
    e = one_event(s)
    return sc.host_word(probe(tmp_path, *lines), sc.host_window(s.telemetry, e["from"], e["to"]),
                        s.telemetry[0][0] if s.telemetry else None)


def test_the_probe_log_five_kinds_and_lines_of_no_known_kind(tmp_path):
    p = probe(tmp_path, "A 50", "P 60 4242", "S 100 12000", "Q 90 7000 tid 4250 CPU 0/TCG", "M 200 3 0 16",
              "", "LOAD 1 0.5", "S 100", "Q 90 7000 4250 x", "S abc 1", "S 300 1")
    assert p.S == [(100, 12000), (300, 1)] and p.Q == [(90, 7000, 4250, "CPU 0/TCG")]
    assert p.P == [(60, 4242)] and p.A == [50] and p.M == [(200, 3, 0, 16)]
    assert p.bad == 4 and p.all == [50, 60, 90, 100, 200, 300]


def test_an_events_host_window_follows_the_runs_own_telemetry_lines():
    lines = lines_every(3000, 5000)
    assert sc.host_window(lines, at(4001), at(4045)) == (LO, HI)
    # A line stamped exactly at an end of the interval is the one used.
    assert sc.host_window(lines, at(4000), at(4060)) == (LO, HI)
    # Across a gap in the telemetry the window reaches to the lines there are.
    gap = lines_every(3000, 5000, skip=(3900, 4200))
    assert sc.host_window(gap, at(4001), at(4045)) == (host(3900 - 60), host(4200 + 60))
    # No run-wide offset: the arrival of each line counts, also when the offset moved in between.
    moved = [(ns + (30 * MS if t >= at(4045) else 0), t) for ns, t in lines]
    assert sc.host_window(moved, at(4001), at(4045)) == (LO, HI + 30 * MS)
    # No line on one side: the event cannot be placed.
    assert sc.host_window(lines_every(4020, 5000), at(4001), at(4045)) is None
    assert sc.host_window(lines_every(3000, 4040), at(4001), at(4045)) is None
    assert sc.host_window([], at(4001), at(4045)) is None


def test_every_host_word(tmp_path):
    s_line = f"S {host(4040)} 38000"
    q_line = f"Q {host(4050)} 21000 tid 9 CPU 0/TCG"
    late = word(tmp_path, P_EARLY, s_line)
    assert (late["word"], late["s_us"], late["q_us"], late["pid"]) == ("host late", 38000, None, 77)
    waited = word(tmp_path, P_EARLY, q_line, f"Q {host(4060)} 9000 tid 8 worker")
    assert (waited["word"], waited["s_us"], waited["q_us"], waited["q_comm"]) == ("QEMU thread waited", None, 21000, "CPU 0/TCG")
    both = word(tmp_path, P_EARLY, s_line, f"S {host(4000)} 11000", q_line)
    assert (both["word"], both["s_us"], both["q_us"]) == ("both", 38000, 21000)
    neither = word(tmp_path, P_EARLY, f"A {host(4000)}", f"S {host(3000)} 12000", f"Q {host(4500)} 9000 tid 9 x")
    assert (neither["word"], neither["s_us"], neither["q_us"], neither["note"]) == ("neither seen", None, None, "")
    # M lines within 1 s of the window come with the word, whatever it is.
    m = word(tmp_path, P_EARLY, f"M {LO - SEC - 1} 9 9 9", f"M {LO - SEC} 1 2 3", f"M {HI + SEC} 4 0 0", f"M {HI + SEC + 1} 9 9 9")
    assert m["word"] == "neither seen" and [x[1:] for x in m["m"]] == [(1, 2, 3), (4, 0, 0)]


def test_what_an_s_line_and_a_q_line_cover(tmp_path):
    def w(line):
        return word(tmp_path, P_EARLY, line)["word"]

    # S covers [ns - late, ns].
    assert w(f"S {LO} 1") == "host late" and w(f"S {LO - 1} 30000") == "neither seen"
    assert w(f"S {HI + 50 * MS} 50000") == "host late" and w(f"S {HI + 50 * MS} 49999") == "neither seen"
    # Q covers [ns - 60 ms, ns], whatever its wait.
    assert w(f"Q {LO} 6000 tid 1 x") == "QEMU thread waited" and w(f"Q {LO - 1} 6000 tid 1 x") == "neither seen"
    assert w(f"Q {HI + 60 * MS} 6000 tid 1 x") == "QEMU thread waited"
    assert w(f"Q {HI + 60 * MS + 1} 90000 tid 1 x") == "neither seen"


def test_no_probe_record(tmp_path):
    s_line = f"S {host(4040)} 38000"
    # No line within 15 s to each side; a P line counts as a line.
    assert word(tmp_path, f"P {LO - 15 * SEC} 77")["word"] == "neither seen"
    far = word(tmp_path, f"P {LO - 15 * SEC - 1} 77", f"A {HI + 15 * SEC + 1}")
    assert far["word"] == "no probe record" and "within 15 s" in far["note"]
    assert word(tmp_path, f"P {LO - 15 * SEC - 1} 77", f"A {HI + 15 * SEC}")["word"] == "neither seen"
    assert word(tmp_path)["word"] == "no probe record"
    # No P line before the event: what the probe watched is not known.
    none = word(tmp_path, s_line, f"P {HI + 1} 77")
    assert none["word"] == "no probe record" and none["note"] == "no P line before the event" and none["s_us"] is None
    # A second P line inside the run: the process changed after the run began.
    second = word(tmp_path, P_EARLY, f"P {host(3500)} 78", s_line)
    assert second["word"] == "no probe record" and second["pid"] == 78 and "pid 78" in second["note"]
    # A second P line before the run's first telemetry line is that boot's.
    assert word(tmp_path, P_EARLY, f"P {host(3000)} 78", s_line)["word"] == "host late"
    # An event that cannot be placed.
    lost = word(tmp_path, P_EARLY, s_line, telemetry=lines_every(4020, 5000))
    assert lost["word"] == "no probe record" and "cannot be placed" in lost["note"]
    assert set(sc.HOST_WORDS) == {"host late", "QEMU thread waited", "both", "neither seen", "no probe record"}


def test_probe_lines_of_a_run_by_class_and_those_outside_every_window(tmp_path):
    flood = mr.Loads([(at(3500), at(4500))], "flood")
    s = paused(telemetry=lines_every(3000, 5000), loads=flood)
    p = probe(tmp_path, P_EARLY,
              f"S {host(2990)} 11000",                      # before the run's first telemetry line: not the run's
              f"S {host(3200)} 12000",                      # between floods, outside the window
              f"S {host(4040)} 38000",                      # in the flood, in the window
              f"Q {host(4050)} 21000 tid 9 CPU 0/TCG",      # in the flood, in the window
              f"Q {host(4400)} 8000 tid 9 CPU 0/TCG",       # in the flood, outside
              f"Q {host(4900)} 7000 tid 8 worker",          # after the flood, outside
              f"S {host(5000)} 13000",                      # at the stop: the run's
              f"S {host(5000) + 1} 14000")                  # after the stop
    run = sc.Probed(s, host(5000), p)
    [e] = run.run.events
    assert e["host"]["word"] == "both" and (run.host_from, run.host_to) == (host(3000), host(5000))
    assert run.lines == {
        "flood between": {"S": [12000], "Q": [], "S outside": 1, "Q outside": 0},
        "flood in": {"S": [38000], "Q": [21000, 8000], "S outside": 0, "Q outside": 1},
        "flood after": {"S": [13000], "Q": [7000], "S outside": 1, "Q outside": 1}}
    # Without a stop stamp the run's host interval ends at its last telemetry line; without
    # host stamps no line is counted and the event has no probe record.
    assert sc.Probed(s, None, p).host_to == host(5000)
    bare = sc.Probed(paused(loads=flood), host(5000), p)
    assert bare.lines == {} and bare.run.events[0]["host"]["word"] == "no probe record"


def telemetry_files(directory, first_ms, last_ms, stop_ms):
    rows = [(n + 1, at(ms)) for n, ms in enumerate(range(first_ms, last_ms + 1, 20))]
    (directory / "telemetry.txt").write_text("".join(json.dumps(
        {"v": 1, "seq": seq, "tNs": t, "runId": 1, "run": "Running", "gen": 1, "echo": 1, "joints": [0] * 5,
         "targets": [0] * 5, "force": 0, "limit": 0, "driven": True, "object": None, "skipped": 0, "refused": 0},
        separators=(",", ":")) + "\n" for seq, t in rows))
    (directory / "telemetry.stamps").write_text("".join(f"{t + OFFSET} 1 {seq}\n" for seq, t in rows))
    with open(directory / "host.txt", "a") as f:
        f.write(f"stop_host_ns {host(stop_ms)}\n")


def test_a_series_against_a_probe_log_void_run_zero_events_files_and_exit_status(tmp_path):
    series = tmp_path / "events"
    swap = (GOOD_MEM[0], "Swap:           2048         501        1547")
    steady(Made(), 3000, skip_ticks=(2505, 2545)).write(series / "run1", mem=swap)                 # VOID, with a gap
    telemetry_files(series / "run1", 0, 3000, 3000)
    made = steady(Made(), 3010, skip_ticks=(2505, 2545), skip_samples=(2501, 2541), command_at=(2524,))
    telemetry_files(made.write(series / "run2"), 0, 3000, 3000)                                    # one event
    telemetry_files(steady(Made(), 3010).write(series / "run3"), 0, 3000, 3000)                    # no event
    log = tmp_path / "hostprobe.log"
    log.write_text(f"A {host(0)}\nP {host(-100)} 77\nS {host(2530)} 31000\nS {host(1000)} 15000\n"
                   f"Q {host(1200)} 6000 tid 9 CPU 1/TCG\nM {host(2600)} 2 0 0\nnot a line\n")

    done = subprocess.run([sys.executable, str(SCRIPT), "--host-probe", str(log), str(series)], capture_output=True, text=True)
    assert done.returncode == 0, done.stderr
    assert (series / "host-probe.txt").read_text() == done.stdout
    md = (series / "host-probe.md").read_text()
    assert "| run2 | 2.541 | unstressed (no flood, no load) | one CPU |" in md and "| host late | 31.0 | - | - | majflt +2 pswpin +0 pswpout +0 |" in md
    out = done.stdout
    assert "1 of no known kind" in out and "1. Every event" in out and "2. Per run and class" in out and "3. Verdict word" in out
    # Every run folder is named once in the first table; the VOID run is in no count.
    folders = [line.split() for line in out.split("1. Every event")[0].splitlines()[2:]]
    assert [(f[0], f[1]) for f in folders] == [("run1", "VOID"), ("run2", "counted"), ("run3", "counted")]
    assert "run1" not in out.split("1. Every event")[1]
    assert "1 event(s) in" in out and "of 2 counted run(s)" in out
    # run3 has no event and the same probe lines: both S lines of the log are outside every window there.
    p = sc.read_probe(log)
    kinds = [(path.name,) + sc.examine_probed(path, 10000, p) for path in sc.run_folders(series)]
    assert [k for _, k, _ in kinds] == ["VOID", "counted", "counted"]
    quiet_run = kinds[2][2]
    assert quiet_run.run.events == [] and sum(c["S outside"] for c in quiet_run.lines.values()) == 2
    assert sum(c["S outside"] for c in kinds[1][2].lines.values()) == 1
    tables = sc.host_tables(series, [(series / n, k, w) for n, k, w in kinds], p)
    assert tables[3][2][-1] == ["all verdicts", 1, 0, 0, 0, 0, 1]
    assert tables[2][2][-1][:5] == ["all counted runs", "all classes", 1, "6.0", 4]

    # Zero events is a result: the tables are there, the exit status is 0.
    only = tmp_path / "quiet"
    telemetry_files(steady(Made(), 3010).write(only / "run1"), 0, 3000, 3000)
    zero = subprocess.run([sys.executable, str(SCRIPT), "--host-probe", str(log), str(only)], capture_output=True, text=True)
    assert zero.returncode == 0 and "0 event(s) in" in zero.stdout and "3. Verdict word" in zero.stdout
    # No counted run, an unreadable log, a wrong call.
    (tmp_path / "empty" / "run1").mkdir(parents=True)
    assert subprocess.run([sys.executable, str(SCRIPT), "--host-probe", str(log), str(tmp_path / "empty")],
                          capture_output=True).returncode == 1
    assert subprocess.run([sys.executable, str(SCRIPT), "--host-probe", str(tmp_path / "no.log"), str(only)],
                          capture_output=True).returncode == 1
    assert subprocess.run([sys.executable, str(SCRIPT), "--host-probe", str(log)], capture_output=True).returncode == 2
    assert subprocess.run([sys.executable, str(SCRIPT), "--host-probe", str(log), str(tmp_path / "nothing-here")],
                          capture_output=True).returncode == 2
