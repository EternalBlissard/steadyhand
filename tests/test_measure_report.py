"""measure_report.py on a small made-up record set, without QNX: the six quantities, a dropped
window, a target change, a Failed run, a void run and records that disagree; and a run under
the starvation load: the three classes at a load window's edges, a gap across a load, and the
load records that refuse a run; and a run under the event-request flood: the same classes from
the flooder's own lines, the flood records that refuse a run, table F with a lost range; and the
supervisor's `c` lines (receipt age and receipts behind per command): tables 3e and 3f, a record
without them, and `c` lines that are damaged or do not fit the log."""
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import measure_report as mr  # noqa: E402

SCRIPT = Path(__file__).resolve().parent / "measure_report.py"
START_NS = 5_000_000_000
GOOD_MEM = ("Mem:            7614        5273         724          15        1943        2340",
            "Swap:           2048          87        1960")


def trace_line(kind, seq=0, target=0, event=-1):
    f = ["0"] * 28
    f[0], f[1], f[12], f[27] = str(kind), str(seq), str(target), str(event)
    return " ".join(f)


class Made:
    """Builds one run's records. Times in microseconds since the supervisor's start."""

    def __init__(self):
        self.trace, self.times, self.meas, self.m = [], [], [f"start {START_NS}"], []
        self.sent, self.windows = [], ["O 0 1"]
        self.generation = 0
        self.target = 0
        self.log = []

    def force(self, us, seq, age=100, reset=False, run_id=1, outcome="run", reply_after_us=50):
        if reset:
            self.trace.append("R")
            self.times.append("R")
            self.generation = 0
        self.generation += 1
        self.trace.append(trace_line(3, target=self.target))
        self.times.append(f"{us} {seq}")
        self.meas.append(f"{seq} {age}")
        self.exchange(us, seq, age, outcome, run_id, reply_after_us)

    def exchange(self, us, seq, age, outcome, run_id, reply_after_us=50, generation=None):
        sent_ns = START_NS + (us - age) * 1000
        gen = self.generation if generation is None else generation
        self.m.append(f"M {seq} {sent_ns} {START_NS + (us + reply_after_us) * 1000} {outcome} {run_id} {gen}")

    def tick(self, us):
        self.generation += 1
        self.trace.append(trace_line(0, target=self.target))
        self.times.append(f"{us} -1")

    def command(self, us, seq, last_hop, age=700, target=None, event=-1, c=None):
        """c: (admission number, receipt ageUs, receipts behind) for a `c` line in .meas; an
        admission other than 0 and 1 makes the log's input a rejected one."""
        if target is not None:
            self.target = target
        self.generation += 1
        if c is not None and c[0] not in (0, 1):
            self.trace.append(trace_line(2, target=self.target))
        else:
            self.trace.append(trace_line(1, seq=seq, target=self.target, event=event))
        if c is not None:
            self.meas.append(f"c {seq} {c[0]} {c[1]} {c[2]}")
        self.times.append(f"{us} -1")
        self.windows.append(f"W {last_hop - 3} {last_hop} 0 409 0 sent 1 30000 {seq} {age} 1")
        self.sent += [f"S {seq}", f"A {seq} run 1 0"]

    def write(self, directory, name="base1", mem=GOOD_MEM, mem_after=GOOD_MEM, swap_limit=None):
        directory.mkdir(parents=True, exist_ok=True)
        files = {".trace": self.trace, ".times": self.times, ".meas": self.meas, ".force.1.meas": self.m,
                 ".producer.1.sent": self.sent, ".producer.1.windows": self.windows, ".log": self.log}
        for suffix, lines in files.items():
            (directory / (name + suffix)).write_text("\n".join(lines) + "\n")
        (directory / "host.txt").write_text(
            f"run 1\nstarted 2026-12-10T12:00:00Z\nbefore {mem[0]}\nbefore {mem[1]}\n"
            f"after {mem_after[0]}\nafter {mem_after[1]}\n"
            + ("" if swap_limit is None else f"swap_limit_mb {swap_limit}\n"))
        return directory


def small_run():
    """Force every 10 ms from 1000 us, ticks 5 ms after each, four commands: the second after a
    dropped window, the third changes the target."""
    made = Made()
    made.force(1000, 1, age=100, reset=True)
    made.tick(6000)
    made.force(11000, 2, age=120)
    made.command(12000, 1, last_hop=4)                      # input 4
    made.tick(16100)
    made.force(21000, 3, age=90)                            # input 6: holds command 1 at 21050
    made.windows.append("G 6 segment")
    made.command(72000, 2, last_hop=9)                      # gap 60000 across the drop
    made.tick(26000 + 50000)
    made.force(81000, 4, age=300)
    made.command(122000, 3, last_hop=10, target=3, event=6)  # gap 50000, consecutive hops
    made.force(131000, 5, age=100)
    made.command(132000, 4, last_hop=11)                    # gap 10000; never held by hand-sim
    made.log = ["supervisor      0.000 ms  exit: 12 inputs logged, 2 timer overruns, max force age 300 us, 0 refused"]
    return made


def test_quantities_of_a_small_run(tmp_path):
    run = mr.load_run(small_run().write(tmp_path / "run1"), 10000)
    v = run.values
    assert v["force_age"] == [100, 120, 90, 300, 100]
    assert v["cadence_supervisor"] == [10000, 10000, 60000, 50000]
    assert v["cadence_source"] == [9980.0, 10030.0, 59790.0, 50200.0]
    assert v["gap_dropped"] == [60000]
    assert v["gap_consecutive"] == [50000, 10000]
    assert v["gap_other"] == []
    assert v["window_age"] == [700, 700, 700, 700]
    # command 1 (stamp 12000) is held with the reply to sample 3 at 21050; command 2 (72000) with
    # sample 4 at 81050; command 3 (122000) with sample 5 at 131050; command 4 with none.
    assert v["delay_all"] == [9050.0, 9050.0, 9050.0]
    assert v["delay_changed"] == [9050.0]
    assert v["tick_spacing"] == [100, 49900]
    assert v["tick_grid"] == [100, 50000]
    assert run.failed is None
    assert run.facts["commands with no application seen"] == 1
    assert run.facts["timer overruns"] == 2
    assert run.facts["largest force age"] == 300
    assert run.facts["largest tick spacing"] == 59900
    assert run.facts["windows dropped"] == 1


def test_delay_ends_only_at_a_reply_of_the_same_run_with_the_generation(tmp_path):
    made = Made()
    made.force(1000, 1, reset=True)
    made.command(2000, 1, last_hop=4)                                 # input 2
    made.exchange(11000, 2, 100, "waiting", run_id=2, generation=9)   # another run: does not count
    made.exchange(21000, 3, 100, "run-unaccepted", run_id=1, generation=3)   # refused by hand-sim
    made.trace.append(trace_line(3))
    made.times.append("21000 3")
    made.meas.append("3 100")
    made.generation += 1
    made.force(31000, 4)
    run = mr.load_run(made.write(tmp_path / "run1"), 10000)
    assert run.values["delay_all"] == [29050.0]


def test_stats_are_nearest_rank_and_keep_every_sample():
    values = list(range(1, 1001))
    assert mr.stats(values) == [1000, 1, 500, 990, 999, 1000]
    assert mr.stats([7]) == [1, 7, 7, 7, 7, 7]
    assert mr.stats([]) == [0, None, None, None, None, None]


def test_a_failed_run_is_valid_and_marked(tmp_path):
    made = small_run()
    made.exchange(141000, 6, 100, "failed", run_id=1)
    made.log.insert(0, "supervisor    141.000 ms  RUN 1 FAILED: force stale. Commands disabled until restart.")
    verdict, reason, run, _ = mr.verdict_of(made.write(tmp_path / "run1"), 10000)
    assert (verdict, reason) == ("VALID", "")
    assert run.failed == "run 1: force stale"
    assert len(run.values["force_age"]) == 5
    # Commands 3 and 4 are held by the Failed reply too: generation 12 of the same run.
    assert run.values["delay_all"] == [9050.0, 9050.0, 9050.0, 9050.0]


def test_void_when_either_memory_reading_breaks_a_limit(tmp_path):
    swap = (GOOD_MEM[0], "Swap:           2048         501        1547")
    low = ("Mem:            7614        6400         100          15        1100        1499", GOOD_MEM[1])
    edge = ("Mem:            7614        6400         100          15        1100        1500",
            "Swap:           2048         500        1548")
    assert mr.verdict_of(small_run().write(tmp_path / "a", mem=swap), 10000)[0] == "VOID"
    assert mr.verdict_of(small_run().write(tmp_path / "b", mem_after=swap), 10000)[0] == "VOID"
    verdict, reason, run, _ = mr.verdict_of(small_run().write(tmp_path / "c", mem_after=low), 10000)
    assert verdict == "VOID" and "available 1499 MB after the run" in reason and run is None
    assert mr.verdict_of(small_run().write(tmp_path / "d", mem=edge, mem_after=edge), 10000)[0] == "VALID"
    (tmp_path / "d" / "host.txt").write_text("run 1\n")
    assert mr.verdict_of(tmp_path / "d", 10000)[0] == "VOID"


def refused(tmp_path, change):
    made = small_run()
    change(made)
    verdict, reason, run, _ = mr.verdict_of(made.write(tmp_path / "run1"), 10000)
    assert verdict == "REFUSED" and run is None, (verdict, reason)
    return reason


def test_records_that_disagree_are_refused(tmp_path):
    def meas_other_sample(made):
        made.meas[2] = "7 120"

    def m_line_missing(made):
        del made.m[1]

    def m_says_waiting(made):
        made.m[2] = made.m[2].replace(" run ", " waiting ")

    def command_not_in_log(made):
        at = made.trace.index(trace_line(1, seq=2, target=0))
        del made.trace[at], made.times[at]
        made.log = []

    def command_seq_differs(made):
        made.sent[2:4] = ["S 9", "A 9 run 1 0"]
        made.windows[3] = made.windows[3].replace(" 2 700 ", " 9 700 ")

    def window_without_send(made):
        made.windows.insert(2, "W 2 5 0 409 0 sent 1 30000 8 700 1")

    def incomplete(made):
        made.trace.append("INCOMPLETE")
        made.times.append("INCOMPLETE")

    def exit_count_differs(made):
        made.log = ["supervisor  0.000 ms  exit: 13 inputs logged, 0 timer overruns, max"]

    assert "force samples" in refused(tmp_path / "1", meas_other_sample)
    assert "sample 3 after sample 1" in refused(tmp_path / "2", m_line_missing)
    assert "force samples" in refused(tmp_path / "3", m_says_waiting)
    assert "command" in refused(tmp_path / "4", command_not_in_log)
    assert "seq 2" in refused(tmp_path / "5", command_seq_differs)
    assert "sent windows" in refused(tmp_path / "6", window_without_send)
    assert "INCOMPLETE" in refused(tmp_path / "7", incomplete)
    assert "13 inputs logged" in refused(tmp_path / "8", exit_count_differs)


def test_last_sample_and_last_send_may_lack_their_answer(tmp_path):
    made = small_run()
    made.trace.append(trace_line(3))
    made.times.append("141000 6")
    made.meas.append("6 100")
    made.sent.append("S 5")
    made.windows.append("W 9 12 0 409 0 sent 1 30000 5 700 1")
    made.log = []
    assert mr.verdict_of(made.write(tmp_path / "run1"), 10000)[0] == "VALID"


def test_the_swap_limit_is_the_one_the_run_was_started_with(tmp_path):
    at_900 = (GOOD_MEM[0], "Swap:           2048         900        1148")
    at_1001 = (GOOD_MEM[0], "Swap:           2048        1001        1047")
    low = ("Mem:            7614        6400         100          15        1100        1499", at_900[1])
    assert mr.verdict_of(small_run().write(tmp_path / "a", mem=at_900), 10000)[0] == "VOID"
    assert mr.verdict_of(small_run().write(tmp_path / "b", mem=at_900, mem_after=at_900, swap_limit=1000),
                         10000)[0] == "VALID"
    verdict, reason, _, _ = mr.verdict_of(small_run().write(tmp_path / "c", mem_after=at_1001, swap_limit=1000), 10000)
    assert verdict == "VOID" and reason == "swap used 1001 MB after the run (limit 1000)"
    # Another swap limit leaves the limit on available memory where it was.
    verdict, reason, _, _ = mr.verdict_of(small_run().write(tmp_path / "d", mem=low, swap_limit=1000), 10000)
    assert verdict == "VOID" and "available 1499 MB before the run" in reason and "swap" not in reason
    # A limit line that is no number voids the run; it is not replaced by the default.
    verdict, reason, _, _ = mr.verdict_of(small_run().write(tmp_path / "e", swap_limit="lots"), 10000)
    assert verdict == "VOID" and "swap limit not understood" in reason

    series = tmp_path / "series"
    small_run().write(series / "run1", mem=at_900, mem_after=at_900, swap_limit=1000)
    small_run().write(series / "run2", name="base2", mem=at_1001, swap_limit=1000)
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(series)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "runs: 2 attempted, 1 VALID, 1 VOID, 0 REFUSED" in r.stdout
    assert "void rule: swap used above 1000 MB (the limit each run was started with), or less than 1500 MB" in r.stdout
    md = (series / "report.md").read_text()
    assert "| run1 | 2026-12-10T12:00:00Z | VALID | 1000 |" in md
    assert "void rule: swap used above 1000 MB" in md


def test_series_report_lists_void_and_refused_runs_and_keeps_them_out_of_the_figures(tmp_path):
    small_run().write(tmp_path / "run1")
    small_run().write(tmp_path / "run2", name="base2",
                      mem=(GOOD_MEM[0], "Swap:           2048         900        1148"))
    bad = small_run()
    bad.meas[2] = "7 120"
    bad.write(tmp_path / "run3", name="base3")
    small_run().write(tmp_path / "run10", name="base10")
    (tmp_path / "clock_probe.txt").write_text("getres_ns 1\nstep_smallest_ns 41\nL 1000\nL 3000\nL 2000\n")
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "runs: 4 attempted, 2 VALID, 1 VOID, 1 REFUSED" in r.stdout
    assert "run2: VOID: swap used 900 MB before the run" in r.stdout
    assert "run3: REFUSED: force samples" in r.stdout
    assert "run10: largest force age 300 us, largest tick spacing 59900 us" in r.stdout
    md = (tmp_path / "report.md").read_text()
    # Force age: five samples per valid run, ten over both; the void and refused runs add none.
    assert "| run1 | 5 | 90 | 100 | 300 | 300 | 300 |" in md
    assert "| all 2 valid runs | 10 | 90 | 100 | 300 | 300 | 300 |" in md
    assert "| run2 | 5 |" not in md and "| run3 | 5 |" not in md
    assert "| 3 | 1000 | 2000 | 3000 | 3000 | 3000 |" in md
    assert md.count("QEMU guest times on a laptop") >= 12
    assert "3x Command gap" not in md
    for line in md.splitlines():
        if line.startswith("**") and "host's memory" not in line:
            assert "QEMU guest times on a laptop" in line, line


def test_verdict_option_and_usage(tmp_path):
    small_run().write(tmp_path / "run1")
    r = subprocess.run([sys.executable, str(SCRIPT), "--verdict", str(tmp_path / "run1")], capture_output=True, text=True)
    assert (r.returncode, r.stdout.strip()) == (0, "VALID")
    (tmp_path / "run1" / "base1.meas").write_text("nothing\n")
    r = subprocess.run([sys.executable, str(SCRIPT), "--verdict", str(tmp_path / "run1")], capture_output=True, text=True)
    assert r.returncode == 1 and r.stdout.startswith("REFUSED: .meas")
    assert subprocess.run([sys.executable, str(SCRIPT)], capture_output=True).returncode == 2


# ---------------------------------------------------------------------------------------
# A run under the starvation load

LOAD_START_US, LOAD_END_US = 30000, 50000


def load_lines(start_us=LOAD_START_US, end_us=LOAD_END_US, pid=77):
    return [f"cpu-load   start pid {pid} policy FIFO priority 15 runmask 0x2 startNs {START_NS + start_us * 1000}",
            f"cpu-load   end pid {pid} elapsedMs 20 passes 5 endNs {START_NS + end_us * 1000}"]


def loaded_run():
    """One load from 30000 to 50000 us. Force inputs on both sides of its start, of its end and
    of the end of the 1000 ms after it; five commands, one of them inside the load."""
    made = Made()
    made.force(1000, 1, age=100, reset=True)
    made.tick(5000)
    made.force(11000, 2, age=200)
    made.command(12000, 1, last_hop=4, age=701)
    made.tick(15000)
    made.force(21000, 3, age=300)
    made.command(22000, 2, last_hop=5, age=702)       # gap 10000, touches no load
    made.force(29999, 4, age=400)                     # 1 us before the load: between loads
    made.force(30000, 5, age=500)                     # the load's startNs: in it
    made.command(31000, 3, last_hop=6, age=703)       # in the load; gap 9000 runs into it
    made.tick(40000)                                  # in the load
    made.force(50000, 6, age=600)                     # the load's endNs: in it
    made.force(50001, 7, age=700)                     # after it
    made.tick(60000)                                  # after it
    made.command(70000, 4, last_hop=7, age=704)       # gap 39000 out of the load
    made.command(80000, 5, last_hop=8, age=705)       # gap 10000, touches no load
    made.force(1050000, 8, age=800)                   # the last microsecond of "after a load"
    made.force(1050001, 9, age=900)                   # between loads again
    return made


def write_loaded(made, directory, lines=None, loads=1, answers=("accepted",), name="load1", where="log"):
    lines = load_lines() if lines is None else lines
    if where == "log":      # where `launcher -l` sends its children's output
        made.log = ["launcher    30 ms  spawn load pid 77: cpu-load (no arguments)"] + lines
    made.write(directory, name=name)
    (directory / "status-lines.txt").write_text(
        "\n".join(['@status {"v":1}'] + (lines if where == "stdout" else []) + ['@status {"v":1}']) + "\n")
    if answers is not None:
        (directory / f"{name}.flood").write_text("".join(a + "\n" for a in answers))
    if loads is not None:
        with open(directory / "host.txt", "a") as f:
            f.write(f"loads {loads}\n")
    return directory


def test_samples_go_to_a_class_by_the_stamp_that_ends_their_interval(tmp_path):
    run = mr.load_run(write_loaded(loaded_run(), tmp_path / "run1"), 10000)
    c = run.by_class
    assert c["force_age"] == {"in": [500, 600], "after": [700, 800], "between": [100, 200, 300, 400, 900]}
    # 2b: each spacing is where its later force input is.
    assert c["cadence_supervisor"] == {"in": [1, 20000], "after": [1, 999999], "between": [10000, 10000, 8999, 1]}
    # 2a goes by the later sample's own timestamp (stamp minus age): sample 5 was taken at 29500,
    # before the load, sample 7 at 49301, still inside it, and sample 9 at 1049101, still after it.
    assert [len(c["cadence_source"][k]) for k in ("in", "after", "between")] == [2, 2, 4]
    assert c["window_age"] == {"in": [703], "after": [704, 705], "between": [701, 702]}
    assert c["tick_spacing"] == {"in": [15000], "after": [10000], "between": [0]}
    assert c["tick_grid"] == {"in": [15000], "after": [25000], "between": [0]}
    for key in mr.CLASSIFIED:
        assert sorted(x for values in c[key].values() for x in values) == sorted(run.values[key]), key
    # 4a goes by hand-sim's reply. Command 2 (22000) is held with the reply to sample 4 at 30049,
    # inside the load; command 3 (31000, in the load) with the reply to sample 6 at 50050, after it.
    assert c["delay_all"]["in"] == [8049.0] and 19050.0 in c["delay_all"]["after"]


def test_a_command_gap_that_touches_a_load_is_3d_and_in_no_other_row(tmp_path):
    run = mr.load_run(write_loaded(loaded_run(), tmp_path / "run1"), 10000)
    assert run.values["gap_load"] == [9000, 39000]
    assert run.values["gap_consecutive"] == [10000, 10000]
    assert run.values["gap_dropped"] == [] and run.values["gap_other"] == []
    # A load wholly between two commands, and a dropped window in the same gap: still 3d only.
    made = loaded_run()
    at = made.trace.index(trace_line(1, seq=3))
    del made.trace[at], made.times[at]
    at = made.windows.index("W 3 6 0 409 0 sent 1 30000 3 703 1")
    made.windows[at] = "G 6 segment"
    del made.sent[4:6]
    run = mr.load_run(write_loaded(made, tmp_path / "run2"), 10000)
    assert run.values["gap_load"] == [48000]
    assert run.values["gap_dropped"] == []


def test_per_load_facts(tmp_path):
    run = mr.load_run(write_loaded(loaded_run(), tmp_path / "run1"), 10000)
    # load, start ms, length ms, commands, force samples, ticks, largest force age, last command
    # from the start, first command from the end
    assert run.per_load == [[1, 30.0, 20.0, 1, 2, 1, 600, 1000, 20000]]
    f = run.facts
    assert (f["loads"], f["commands in the loads"], f["force samples in the loads"], f["ticks in the loads"]) == (1, 1, 2, 1)
    assert (f["largest force age in a load"], f["largest force age after a load"],
            f["largest force age between loads"]) == (600, 800, 900)
    assert (f["largest tick spacing in a load"], f["largest tick spacing after a load"],
            f["largest tick spacing between loads"]) == (25000, 20000, 10000)
    assert f["sent windows with no stamp"] == 0


def test_load_records_that_refuse_a_run(tmp_path):
    def verdict(n, **how):
        v, reason, run, _ = mr.verdict_of(write_loaded(loaded_run(), tmp_path / str(n), **how), 10000)
        assert run is None or v == "VALID"
        return v, reason

    assert verdict(0) == ("VALID", "")
    assert verdict("0b", where="stdout") == ("VALID", "")    # a launcher without -l
    v, reason = verdict(1, lines=load_lines()[:1])
    assert v == "REFUSED" and "start line of load pid 77 has no end line" in reason
    v, reason = verdict(2, loads=2)
    assert v == "REFUSED" and reason == "1 load windows, 2 loads wanted"
    v, reason = verdict(3, answers=("rejected: load active",))
    assert v == "REFUSED" and "not `accepted`" in reason
    v, reason = verdict(4, answers=("accepted", "accepted"))
    assert v == "REFUSED" and "2 accepted answers" in reason
    v, reason = verdict(5, lines=[], answers=None)        # the loop never ran
    assert v == "REFUSED" and reason == "0 load windows, 1 loads wanted"
    v, reason = verdict(6, lines=load_lines() + load_lines(45000, 60000, pid=78), loads=2, answers=None)
    assert v == "REFUSED" and "overlap" in reason
    v, reason = verdict(7, lines=[load_lines()[0][:40], load_lines()[1]])
    assert v == "REFUSED" and "not whole" in reason
    # The memory rule comes first, as for any run.
    d = write_loaded(loaded_run(), tmp_path / "8")
    (d / "host.txt").write_text((d / "host.txt").read_text().replace("          87 ", "         900 "))
    assert mr.verdict_of(d, 10000)[0] == "VOID"


def test_series_report_under_the_load_has_three_class_tables_per_quantity(tmp_path):
    write_loaded(loaded_run(), tmp_path / "run1")
    write_loaded(loaded_run(), tmp_path / "run2", name="load2")
    write_loaded(loaded_run(), tmp_path / "run3", name="load3", lines=load_lines()[:1])
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "runs: 3 attempted, 2 VALID, 0 VOID, 1 REFUSED" in r.stdout
    assert "run3: REFUSED: the start line of load pid 77 has no end line" in r.stdout
    assert ("run1: 1 loads; largest force age / largest tick spacing, us: in a load 600 / 25000; "
            "after a load 800 / 20000; between loads 900 / 10000") in r.stdout
    md = (tmp_path / "report.md").read_text()
    titles = [line for line in md.splitlines() if line.startswith("**")]
    for key, title in mr.QUANTITIES:
        if key in mr.CLASSIFIED:
            for _, text in mr.CLASSES:
                assert any(t.startswith(f"**{title}; {text}. ") for t in titles), (title, text)
            assert not any(t.startswith(f"**{title}. ") for t in titles), title
    assert any(t.startswith("**3d Command gap across a load. ") for t in titles)
    assert any(t.startswith("**3a Command gap, windows of consecutive hops; gaps that touch no load. ") for t in titles)
    assert "| run1 | 2 | 500 | 500 | 600 | 600 | 600 |" in md               # force age in a load
    assert "| all 2 valid runs under the load | 4 | 9000 | 9000 | 39000 | 39000 | 39000 |" in md   # 3d
    assert "| run2 | 1 | 30.0 | 20.0 | 1 | 2 | 1 | 600 | 1000 | 20000 |" in md
    for t in titles:
        if "host's memory" not in t:
            assert "QEMU guest times on a laptop" in t, t


def test_a_run_without_load_windows_reports_as_before(tmp_path):
    run = mr.load_run(small_run().write(tmp_path / "run1"), 10000)
    assert run.loads is None and run.per_load == [] and "loads" not in run.facts
    assert all(not values for by in run.by_class.values() for values in by.values())
    # The launcher's status lines alone do not make it a run under the load.
    (tmp_path / "run1" / "status-lines.txt").write_text('@status {"v":1}\n')
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "load" not in r.stdout and "load" not in (tmp_path / "report.md").read_text()


# ---------------------------------------------------------------------------------------
# A run under the event-request flood (fixtures/event_flood.cpp)

def flood_lines(start_us=LOAD_START_US, end_us=LOAD_END_US, pid=88, eperm=3, other=0, late=1):
    return [f"event-flood start pid {pid} policy RR priority 10 runmask 0x3 startNs {START_NS + start_us * 1000}",
            f"event-flood end pid {pid} elapsedMs 20 sent {eperm + other} eperm {eperm} other {other} "
            f"latePeriods {late} endNs {START_NS + end_us * 1000}"]


def refused_line(ms, pid=88):
    return f"supervisor  {ms:9.3f} ms  REFUSED launcher request from pid {pid}: not the authorized sender"


def status_line(ms, held):
    return ('@status {"v":1,"ms":%d,"tickMs":10,"source":"RecordedEmg","runId":1,"run":"Running",'
            '"failReason":"None","mode":"ACTIVE","target":0,"refused":0,"held":%d}' % (ms, held))


def events_line(ms, lost, entries):
    return ('@events {"v":1,"ms":%d,"runId":1,"run":"Running","more":false,"lost":%s,"next":[1,12],"e":%s}'
            % (ms, lost, entries))


def write_flooded(made, directory, lines=None, floods=1, refused_at=(31, 32, 49), name="evf1", extra_log=()):
    """The launcher's clock runs 1 ms ahead of the supervisor's (its spawn line says 1 ms)."""
    inputs = sum(1 for line in made.trace if line != "R")
    made.log = (["launcher        1 ms  spawn supervisor pid 5: -o /dev/shmem/evf1"]
                + [refused_line(ms) for ms in refused_at]
                + ["supervisor     40.000 ms  ACTIVE     -> HOLD_SAFE  event=enteredHold",       # in the flood
                   "supervisor     60.000 ms  HOLD_SAFE  -> RECOVERING event=recoveryStarted",   # not out of ACTIVE
                   "supervisor   2000.000 ms  ACTIVE     -> ACTIVE     event=targetChanged",     # stays ACTIVE
                   "launcher       41 ms  event request FAILED: Interrupted function call",      # 40 ms: in the flood
                   "launcher     1051 ms  status request FAILED: Interrupted function call"]     # 1050 ms: after
                + list(extra_log)
                + [f"supervisor   3000.000 ms  exit: {inputs} inputs logged, 4 timer overruns, max force age 900 us, "
                   f"{len(refused_at)} refused messages, 2 event requests throttled"])
    made.write(directory, name=name)
    (directory / "status-lines.txt").write_text("\n".join([
        status_line(21, 0),                                                          # between
        status_line(36, 2),                                                          # in: held grew by 2
        events_line(41, "[1,5,1,9]", "[[1,10,3,5,7,88,0],[1,11,3,1,2,0,1]]"),        # in: 5 entries lost
        events_line(61, "[1,20,2,3]", "[]"),                                         # after: across a run change
        "@events not json",
        "a line of some child",
        status_line(2000, 5),                                                        # between: held grew by 3
    ]) + "\n")
    if lines is None:
        lines = flood_lines()
    if lines is not False:
        (directory / f"{name}.evflood").write_text("".join(x + "\n" for x in lines))
    if floods is not None:
        with open(directory / "host.txt", "a") as f:
            f.write(f"floods {floods}\n")
    return directory


def test_flood_windows_give_the_same_classes_and_3d(tmp_path):
    run = mr.load_run(write_flooded(loaded_run(), tmp_path / "run1"), 10000)
    assert run.loads.kind == "flood" and run.loads.windows == [(START_NS + 30_000_000, START_NS + 50_000_000)]
    assert run.by_class["force_age"] == {"in": [500, 600], "after": [700, 800], "between": [100, 200, 300, 400, 900]}
    assert run.values["gap_load"] == [9000, 39000] and run.values["gap_consecutive"] == [10000, 10000]
    f = run.facts
    assert (f["floods"], f["commands in the floods"], f["force samples in the floods"], f["ticks in the floods"]) == (1, 1, 2, 1)
    assert (f["largest force age in a flood"], f["largest force age after a flood"],
            f["largest force age between floods"]) == (600, 800, 900)
    assert f["largest tick spacing in a flood"] == 25000
    assert f["largest command-to-application delay in a flood"] == 8049.0
    assert "loads" not in f


def test_flood_records_that_refuse_a_run(tmp_path):
    def verdict(n, **how):
        v, reason, run, _ = mr.verdict_of(write_flooded(loaded_run(), tmp_path / str(n), **how), 10000)
        assert run is None or v == "VALID"
        return v, reason

    assert verdict(0) == ("VALID", "")
    v, reason = verdict(1, lines=flood_lines()[:1])
    assert v == "REFUSED" and reason == "the start line of flood pid 88 has no end line"
    v, reason = verdict("1b", lines=[flood_lines()[0] + " TEST: no clock bound", "Alarm clock"])
    assert v == "REFUSED" and reason == "the start line of flood pid 88 has no end line"
    v, reason = verdict(2, floods=2)
    assert v == "REFUSED" and reason == "1 flood windows, 2 floods wanted"
    v, reason = verdict("2b", lines=False)                     # the loop never ran
    assert v == "REFUSED" and reason == "0 flood windows, 1 floods wanted"
    v, reason = verdict(3, lines=flood_lines(eperm=2, other=1), refused_at=(31, 32))
    assert v == "REFUSED" and "1 request(s) answered with something other than EPERM" in reason
    v, reason = verdict(4, refused_at=(31, 32))
    assert v == "REFUSED" and reason == ("flood pid 88 had 3 requests refused; the supervisor's log has 2 "
                                         "REFUSED lines for it")
    v, reason = verdict(5, refused_at=(31, 32, 48, 49))
    assert v == "REFUSED" and "log has 4 REFUSED lines" in reason
    v, reason = verdict(6, lines=flood_lines(eperm=2) + flood_lines(45000, 60000, pid=89, eperm=1), floods=2,
                        extra_log=[refused_line(46, pid=89)], refused_at=(31, 32))
    assert v == "REFUSED" and "overlap" in reason
    v, reason = verdict(7, lines=flood_lines()[1:])
    assert v == "REFUSED" and "without its start line" in reason
    v, reason = verdict(8, lines=["sh: ./event_flood: not found"])
    assert v == "REFUSED" and "not a line of event_flood" in reason
    # A refusal of some other sender's request is not a flood's and refuses nothing.
    assert verdict(9, extra_log=[refused_line(2500, pid=7)]) == ("VALID", "")
    # The memory rule comes first, as for any run.
    d = write_flooded(loaded_run(), tmp_path / "10")
    (d / "host.txt").write_text((d / "host.txt").read_text().replace("          87 ", "         900 "))
    assert mr.verdict_of(d, 10000)[0] == "VOID"


def test_both_kinds_in_one_run_are_refused(tmp_path):
    d = write_flooded(loaded_run(), tmp_path / "a")
    with open(d / "host.txt", "a") as f:
        f.write("loads 1\n")
    assert mr.verdict_of(d, 10000)[:2] == ("REFUSED", "both a starvation load and an event-request flood in one run")
    d = write_flooded(loaded_run(), tmp_path / "b")
    (d / "evf1.flood").write_text("accepted\n")
    assert mr.verdict_of(d, 10000)[0] == "REFUSED"
    d = write_flooded(loaded_run(), tmp_path / "c", extra_log=load_lines(2_000_000, 2_020_000))
    assert mr.verdict_of(d, 10000)[:2] == ("REFUSED", "both a starvation load and an event-request flood in one run")


def test_table_f_of_a_small_flooded_run(tmp_path):
    run = mr.load_run(write_flooded(loaded_run(), tmp_path / "run1"), 10000)
    c = run.flood

    def row(cls):
        return [c[cls][k] for k in mr.FLOOD_COUNTS]

    # floods, sent, refused, late, REFUSED lines, out of ACTIVE, @events, Refused entries, other
    # entries, lost ranges, entries lost, ranges across runs, @status, held growth, event request
    # FAILED, status request FAILED
    assert row("in") == [1, 3, 3, 1, 3, 1, 1, 1, 1, 1, 5, 0, 1, 2, 1, 0]
    assert row("after") == [0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1, 0, 0, 0, 1]
    assert row("between") == [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 0, 0]
    r = run.flood_run
    assert (r["timer overruns"], r["refused messages (supervisor's closing count)"], r["event requests throttled"],
            r["last held"], r["@ lines not understood"]) == (4, 3, 2, 5, 1)
    assert r["bytes of the log"] == (tmp_path / "run1" / "evf1.log").stat().st_size
    assert r["bytes of status-lines.txt"] == (tmp_path / "run1" / "status-lines.txt").stat().st_size
    # A launcher line is classed by its own ms from the launcher's start, which the spawn line
    # puts 1 ms before the supervisor's: 30 ms of the launcher is 1 ms before the flood.
    d = write_flooded(loaded_run(), tmp_path / "run2")
    text = (d / "status-lines.txt").read_text().replace(status_line(36, 2), status_line(30, 2))
    (d / "status-lines.txt").write_text(text)
    c = mr.load_run(d, 10000).flood
    assert (c["in"]["@status lines"], c["between"]["@status lines"], c["between"]["growth of held"]) == (0, 3, 5)


def test_series_report_under_the_flood_has_the_class_tables_and_table_f(tmp_path):
    write_flooded(loaded_run(), tmp_path / "run1")
    write_flooded(loaded_run(), tmp_path / "run2", name="evf2")
    write_flooded(loaded_run(), tmp_path / "run3", name="evf3", refused_at=(31,))
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "runs: 3 attempted, 2 VALID, 0 VOID, 1 REFUSED" in r.stdout
    assert "run3: REFUSED: flood pid 88 had 3 requests refused" in r.stdout
    assert ("run1: 1 floods; largest force age / largest tick spacing, us: in a flood 600 / 25000; "
            "after a flood 800 / 20000; between floods 900 / 10000") in r.stdout
    assert "    requests sent 3, refused 3; entries in lost ranges 5; last held 5" in r.stdout
    md = (tmp_path / "report.md").read_text()
    titles = [line for line in md.splitlines() if line.startswith("**")]
    for key, title in mr.QUANTITIES:
        if key in mr.CLASSIFIED:
            for _, text in mr.FLOOD_CLASSES:
                assert any(t.startswith(f"**{title}; {text}. ") for t in titles), (title, text)
    assert any(t.startswith("**3d Command gap across a flood. ") for t in titles)
    assert any(t.startswith("**3a Command gap, windows of consecutive hops; gaps that touch no flood. ") for t in titles)
    assert any(t.startswith("**F Under the event-request flood: requests") for t in titles)
    assert any(t.startswith("**F Under the event-request flood: per run") for t in titles)
    assert "| run1 | in a flood | 1 | 3 | 3 | 1 | 3 | 1 | 1 | 1 | 1 | 1 | 5 | 0 | 1 | 2 | 1 | 0 |" in md
    assert "| all 2 valid runs under the flood | whole run | 2 | 6 | 6 | 2 | 6 | 2 | 4 | 2 | 2 | 4 | 10 | 2 | 6 | 10 | 2 | 2 |" in md
    assert " load" not in md.replace("the load's", "")   # no word of the starvation load in a flood report
    for t in titles:
        if "host's memory" not in t:
            assert "QEMU guest times on a laptop" in t, t


# ---------------------------------------------------------------------------------------
# The supervisor's `c` lines: receipt age at admission (3e) and receipts behind (3f)

def receipt_run():
    """Six commands: four admitted (ages 900, 1100, 1000, 1200; behind 0, 0, 1, 0), one whose
    receipt had expired (age 1990000, behind 0) and one whose receipt was not found."""
    made = Made()
    made.force(1000, 1, reset=True)
    made.command(12000, 1, last_hop=4, c=(1, 900, 0))
    made.command(62000, 2, last_hop=5, c=(1, 1100, 0))
    made.command(112000, 3, last_hop=6, c=(1, 1000, 1))
    made.command(162000, 4, last_hop=7, c=(5, 1990000, 0))
    made.command(212000, 5, last_hop=8, c=(3, 0, 0))
    made.command(262000, 6, last_hop=9, c=(1, 1200, 0))
    made.force(271000, 2)
    return made


def test_receipt_ages_and_receipts_behind_of_a_run(tmp_path):
    run = mr.load_run(receipt_run().write(tmp_path / "run1"), 10000)
    assert [(x[2], x[3], x[4], x[5]) for x in run.receipts] == [
        (1, 1, 900, 0), (2, 1, 1100, 0), (3, 1, 1000, 1), (4, 5, 1990000, 0), (5, 3, 0, 0), (6, 1, 1200, 0)]
    assert [x[0] for x in run.receipts][:2] == [START_NS + 12000 * 1000, START_NS + 62000 * 1000]
    assert all(x[1] is None for x in run.receipts) and run.receipt_per_load == []
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    md = (tmp_path / "report.md").read_text()
    titles = [line for line in md.splitlines() if line.startswith("**")]
    assert sum(t.startswith("**3e Receipt age at admission") for t in titles) == 1
    assert sum(t.startswith("**3e Answers to every command input") for t in titles) == 1
    assert sum(t.startswith("**3f Receipts behind at admission") for t in titles) == 1
    assert not any(t.startswith("**3e Per ") for t in titles)
    # 3e: the admitted commands only, the expired one's age is not among them.
    assert "| run1 | 4 | 900 | 1000 | 1200 | 1200 | 1200 |" in md
    # answers: commands, the eight answers by number, the ages of the expired.
    assert "| run1 | 6 | 0 | 4 | 0 | 1 | 0 | 1 | 0 | 0 | 1990000 |" in md
    assert "| all 1 valid runs | 6 | 0 | 4 | 0 | 1 | 0 | 1 | 0 | 0 | 1990000 |" in md
    # 3f: admitted, behind 0, behind 1, largest, largest among found and not admitted, unknown.
    assert "| run1 | 4 | 3 | 1 | 1 | 0 | 1 |" in md


def test_a_record_without_c_lines_reads_as_before(tmp_path):
    run = mr.load_run(small_run().write(tmp_path / "run1"), 10000)
    assert run.receipts is None
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "3e" not in r.stdout and "3f" not in r.stdout and "eceipt" not in (tmp_path / "report.md").read_text()
    assert mr.read_meas(mr.find_prefix(tmp_path / "run1"))[1][0] == (1, 100)   # tests/stall_cases.py reads this way


def c_refused(tmp_path, change):
    made = receipt_run()
    change(made)
    try:
        mr.load_run(made.write(tmp_path / "run1"), 10000)
    except mr.Refused as e:
        return str(e)
    return None


def test_c_lines_that_are_damaged_or_do_not_fit_the_log_are_refused(tmp_path):
    def at(made, seq):
        return next(i for i, line in enumerate(made.meas) if line.startswith(f"c {seq} "))

    def damage(text):
        def change(made):
            made.meas[at(made, 3)] = text
        return change

    assert c_refused(tmp_path / "ok", lambda made: None) is None
    for n, text in enumerate(["c 3 1 1000", "c 3 1 1000 1 7", "c 3 1 -5 1", "c 3 one 1000 1", "c 3 8 1000 1", "c"]):
        assert "not `c <seq> <admission> <ageUs> <behind>`" in c_refused(tmp_path / f"d{n}", damage(text)), text
    assert "`c` lines" in c_refused(tmp_path / "less", lambda made: made.meas.pop(at(made, 6)))
    assert "does not fit command input 3" in c_refused(tmp_path / "seq", damage("c 9 1 1000 1"))
    # A command the log has as a command cannot have been answered expired, and the other way round.
    assert "does not fit command input 3" in c_refused(tmp_path / "kind", damage("c 3 5 1000 1"))
    assert "says admitted" in c_refused(tmp_path / "back", lambda made: made.meas.__setitem__(at(made, 4), "c 4 1 1000 0"))


def receipt_loaded_run(first_after=(5, 1995000, 0)):
    """The load of loaded_run() (30000 to 50000 us); the first command after it cites the window
    held through the load."""
    made = Made()
    made.force(1000, 1, reset=True)
    made.command(12000, 1, last_hop=4, c=(1, 900, 0))        # between loads
    made.command(31000, 2, last_hop=5, c=(1, 2500, 1))       # in the load
    made.force(50001, 2)
    made.command(51000, 3, last_hop=6, c=first_after)        # after the load
    made.command(70000, 4, last_hop=7, c=(1, 1000, 2))       # after the load
    made.force(1050001, 3)
    made.command(1051000, 5, last_hop=8, c=(1, 1100, 0))     # between loads again
    return made


def test_receipts_under_the_load_go_to_classes_and_each_load_gets_a_row(tmp_path):
    run = mr.load_run(write_loaded(receipt_loaded_run(), tmp_path / "run1"), 10000)
    assert [x[1] for x in run.receipts] == ["between", "in", "after", "after", "between"]
    # load, expired in or after it, their ages, the first command after its end: answer, age, stamp
    assert run.receipt_per_load == [[1, 1, "1995000", "receipt expired", 1995000, 1000]]
    write_loaded(receipt_loaded_run(first_after=(1, 1995000, 0)), tmp_path / "run2", name="load2")
    r = subprocess.run([sys.executable, str(SCRIPT), "--tick-ms", "10", str(tmp_path)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert ("receipts: 1 of 1 loads with exactly one command answered `receipt expired` in or up to 1000 ms "
            "after it; first command after a load admitted: none") in r.stdout
    assert ("receipts: 0 of 1 loads with exactly one command answered `receipt expired` in or up to 1000 ms "
            "after it (not: load 1); first command after a load admitted: load 1") in r.stdout
    md = (tmp_path / "report.md").read_text()
    titles = [line for line in md.splitlines() if line.startswith("**")]
    for _, text in mr.CLASSES:
        assert any(t.startswith(f"**{mr.RECEIPT_AGE}; {text}. ") for t in titles), text
    assert any(t.startswith("**3e Per load: ") for t in titles)
    assert "| run1 | in a load | 1 | 0 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | - |" in md
    assert "| run1 | after a load (the 1000 ms after its end) | 2 | 0 | 1 | 0 | 0 | 0 | 1 | 0 | 0 | 1995000 |" in md
    assert "| run1 | 1 | 1 | 1995000 | receipt expired | 1995000 | 1000 |" in md
    # 3f, run1 after a load: one admitted, 2 behind; the expired one was found, 0 behind.
    assert "| run1 | after a load (the 1000 ms after its end) | 1 | 0 | 0 | 1 | 2 | 0 | 0 |" in md
    for t in titles:
        if "host's memory" not in t:
            assert "QEMU guest times on a laptop" in t, t
