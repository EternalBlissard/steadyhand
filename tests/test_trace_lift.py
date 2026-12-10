"""trace_lift.py on small hand-written files in the format of docs/trace.md, without QNX."""
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent / "trace_lift.py"
EMG, READER, LOAD, OTHER = 20, 30, 40, 50


class Scene:
    """A capture the way traceprinter prints it: CPU 1 has emg-resmgr and the load, CPU 0 the reader."""

    def __init__(self, pids=None):
        self.t = 0x1000
        self.kev = [" -- KERNEL EVENTS -- "]
        self.pids = pids if pids is not None else {"emg-resmgr": EMG, "emg_reader": READER, "cpu-load": LOAD}
        self.watch = []
        self.buffer(1)
        self.thread("THRECEIVE", EMG, 30)
        self.thread("THRUNNING", LOAD, 15)

    def event(self, cls, name, rest="", cpu=1):
        self.t += 0x10
        self.kev.append(f"t:0x{self.t:x} CPU:{cpu:02d} {cls:<16}:{name:<19}{rest}")
        return self

    def buffer(self, sequence):
        self.event("CONTROL", "BUFFER", f"sequence = {sequence}, num_events = 100")
        self.kev.append("")
        return self

    def thread(self, state, pid, priority, cpu=1):
        return self.event("THREAD", state, f"pid:{pid} tid:1 priority:{priority} policy:1", cpu)

    def read_sent(self, sender=READER, priority=9):
        """The reader's send on CPU 0 makes emg-resmgr's receive-blocked thread ready at 9."""
        self.thread("THRUNNING", sender, priority, cpu=0)
        self.event("COMM", "SND_MESSAGE", f"rcvid:0x00000003 pid:{EMG}", cpu=0)
        self.thread("THREPLY", sender, priority, cpu=0)
        return self.thread("THREADY", EMG, priority, cpu=0)

    def pulse(self):
        """The timer's pulse is queued; the interrupt thread had taken the load off the CPU."""
        self.thread("THREADY", LOAD, 15)
        self.event("SYSTEM", "TIMER", f"pid:{EMG} tid:0 timer_id:0 flags:0x00000011 ACTIVE TARGET_PROCESS")
        return self.event("COMM", "SND_PULSE_EXE", f"scoid:0x00010001 pid:{EMG}")

    def receive(self, rcvid, sender=READER):
        self.event("KER_EXIT", "MSG_RECEIVEV/14")
        self.kev += [f"                     rcvid:0x{rcvid:08x}",
                     '                   rmsg[0]:"" (0x00000101 0x000006a8 0x00000000)',
                     f"                 info->pid:{sender}",
                     "            info->priority:9"]
        return self

    def served_at(self, priority, with_read=True):
        """emg-resmgr's thread runs, takes the read and the pulse, blocks again; the load runs on."""
        self.thread("THRUNNING", EMG, priority)
        if with_read:
            self.receive(3)
        self.receive(0)
        self.thread("THRECEIVE", EMG, 30)
        return self.thread("THRUNNING", LOAD, 15)

    def lifted_case(self):
        self.read_sent().pulse()
        self.thread("THREADY", EMG, 30)
        return self.served_at(30)

    def run(self, tmp_path, watch=False):
        (tmp_path / "t.kev.txt").write_text("\n".join(self.kev) + "\n")
        (tmp_path / "t.pids").write_text("".join(f"{k} {v} -\n" for k, v in self.pids.items()))
        args = [sys.executable, str(SCRIPT), str(tmp_path / "t.kev.txt"), str(tmp_path / "t.pids")]
        if watch:
            (tmp_path / "t.watch").write_text("".join(f"S {a} {b} {s} {p}\n" for a, b, s, p in self.watch))
            args += ["--watch", str(tmp_path / "t.watch")]
        p = subprocess.run(args, capture_output=True, text=True)
        return p.returncode, p.stdout


def test_lifted_cases_are_counted(tmp_path):
    s = Scene()
    s.lifted_case().lifted_case()
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert out.startswith("trace-lift cases=2 lifted=2 not_lifted=0 unclear=0 pulses_while_receive_blocked=0 held_reads=2 lost_buffers=0\n"), out
    assert "first LIFTED: pulse queued at capture line" in out
    assert "2 at priority 30" in out and "ran at 9: 0 time(s)" in out
    assert "before the thread blocked in its receive: 0" in out


def test_load_running_again_before_the_thread_blocks_is_counted(tmp_path):
    s = Scene()
    s.read_sent().pulse()
    s.thread("THREADY", EMG, 30)
    s.thread("THRUNNING", EMG, 30)
    s.receive(3)
    s.thread("THREADY", EMG, 9)      # the thread falls to 9 after the read: the load takes the CPU
    s.thread("THRUNNING", LOAD, 15)
    s.thread("THREADY", LOAD, 15)
    s.served_at(30, with_read=False)
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert "cases=1 lifted=1" in out and "before the thread blocked in its receive: 1" in out, out


def test_not_lifted_when_the_thread_next_runs_at_9(tmp_path):
    s = Scene()
    s.lifted_case()
    s.read_sent().pulse()
    s.thread("THREADY", LOAD, 15)   # the load has ended its turn; the thread runs at 9 only then
    s.served_at(9)
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert "cases=2 lifted=1 not_lifted=1 unclear=0" in out, out
    assert "first NOT LIFTED: pulse queued at capture line" in out
    assert "1 at priority 9" in out and "ran at 9: 1 time(s)" in out


def test_pulse_while_receive_blocked_is_not_a_case(tmp_path):
    s = Scene()
    s.lifted_case()
    s.pulse()
    s.thread("THREADY", EMG, 30)
    s.served_at(30, with_read=False)
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert "cases=1 lifted=1 not_lifted=0 unclear=0 pulses_while_receive_blocked=1 held_reads=1" in out, out


def test_buffer_gap_is_not_checked(tmp_path):
    s = Scene()
    s.lifted_case()
    s.buffer(3)
    s.lifted_case()
    code, out = s.run(tmp_path)
    assert code == 1
    assert out.startswith("trace-lift NOT CHECKED: 1 lost trace buffer(s)"), out


def test_dropped_event_is_not_checked(tmp_path):
    s = Scene()
    s.lifted_case()
    s.event("CONTROL", "DROPPED", "dropped_events = 5440")
    code, out = s.run(tmp_path)
    assert code == 1
    assert out.startswith("trace-lift NOT CHECKED: 1 lost trace buffer(s) or DROPPED event(s)"), out


def test_missing_pid_in_the_pids_file_is_not_checked(tmp_path):
    s = Scene(pids={"emg-resmgr": EMG, "cpu-load": LOAD})
    s.lifted_case()
    code, out = s.run(tmp_path)
    assert code == 1
    assert out.startswith("trace-lift NOT CHECKED: no pid of emg_reader"), out


def test_pid_absent_from_the_capture_is_not_checked(tmp_path):
    s = Scene(pids={"emg-resmgr": EMG, "emg_reader": READER, "cpu-load": 99})
    s.lifted_case()
    code, out = s.run(tmp_path)
    assert code == 1
    assert out.startswith("trace-lift NOT CHECKED: no thread event of cpu-load (pid 99)"), out


def test_no_case_at_all_is_not_checked(tmp_path):
    s = Scene()
    s.pulse()
    s.thread("THREADY", EMG, 30)
    s.served_at(30, with_read=False)
    code, out = s.run(tmp_path)
    assert code == 1
    assert out.startswith("trace-lift NOT CHECKED: no pulse was queued during a wait at 9"), out


def test_running_at_30_without_a_preempted_load_is_unclear(tmp_path):
    s = Scene()
    s.read_sent()
    s.event("COMM", "SND_PULSE_EXE", f"scoid:0x00010001 pid:{EMG}")   # the load is still RUNNING
    s.served_at(30)
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert "cases=1 lifted=0 not_lifted=0 unclear=1" in out, out
    assert "UNCLEAR: pulse at capture line" in out and "while the load's thread was THRUNNING" in out


def test_wait_at_9_after_another_sender_is_unclear(tmp_path):
    s = Scene()
    s.lifted_case()
    s.read_sent(sender=OTHER).pulse()
    s.thread("THREADY", EMG, 30)
    s.served_at(30, with_read=False)
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert "cases=2 lifted=1 not_lifted=0 unclear=1" in out and "held_reads=1" in out, out
    assert f"does not follow a send of the reader (sender pid {OTHER})" in out


def test_case_cut_by_the_end_of_the_capture_is_unclear(tmp_path):
    s = Scene()
    s.lifted_case()
    s.read_sent().pulse()
    s.thread("THRUNNING", LOAD, 15)
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert "cases=2 lifted=1 not_lifted=0 unclear=1" in out and "the capture ends before the thread runs" in out, out


def test_events_outside_the_load_window_are_not_counted(tmp_path):
    s = Scene()
    s.lifted_case()
    s.thread("THDEAD", LOAD, 15)
    s.read_sent()
    s.event("COMM", "SND_PULSE_EXE", f"scoid:0x00010001 pid:{EMG}")
    s.thread("THRUNNING", EMG, 9)
    code, out = s.run(tmp_path)
    assert code == 0, out
    assert "cases=1 lifted=1 not_lifted=0 unclear=0" in out and "held_reads=1" in out, out


def test_watcher_samples_are_compared_and_a_disagreement_is_printed(tmp_path):
    s = Scene()
    s.read_sent()
    inside = s.t          # the thread is READY at 9 from here
    s.pulse()
    s.thread("THREADY", EMG, 30)
    s.served_at(30)
    blocked = s.t         # receive-blocked at 30 here
    s.lifted_case()
    s.watch = [(inside, inside + 1, "READY", 9), (blocked - 1, blocked, "READY", 9), (blocked - 1, blocked, "RECEIVE", 30)]
    code, out = s.run(tmp_path, watch=True)
    assert code == 0, out
    assert "watcher cross-check: 2 sample(s) READY at 9 in the window, 1 inside a wait at 9 of the trace, 1 not: 0x" in out, out
