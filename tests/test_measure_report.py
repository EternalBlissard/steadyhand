"""measure_report.py on a small made-up record set, without QNX: the six quantities, a dropped
window, a target change, a Failed run, a void run and records that disagree."""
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

    def command(self, us, seq, last_hop, age=700, target=None, event=-1):
        if target is not None:
            self.target = target
        self.generation += 1
        self.trace.append(trace_line(1, seq=seq, target=self.target, event=event))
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
