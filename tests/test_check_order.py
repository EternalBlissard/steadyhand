"""check_order.py on small hand-written files in the format of docs/trace.md, without QNX."""
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent / "check_order.py"
NAME = "t"
LAUNCHER, SUPERVISOR, FORCE, PRODUCER, ROGUE = 10, 20, 30, 40, 50
CONNECT, COMMAND, FORCE_MSG, AUTHORIZE, RESTART, STATUS, QUIT, EVENTS = 0x100, 0x5301, 0x5302, 0x5303, 0x5304, 0x5305, 0x5306, 0x5307


def trace_line(kind, a=0):
    f = [0] * 28
    f[0], f[1] = kind, a
    return " ".join(map(str, f))


class Scene:
    """One small run, written the way the guest and traceprinter write it."""

    def __init__(self):
        self.t = 0x1000
        self.kev = [" -- KERNEL EVENTS -- "]
        self.requests, self.trace, self.times, self.refused = [], [], [], []
        self.sent = {FORCE: [], PRODUCER: [], ROGUE: []}
        self.buffer(1)
        self.event("THREAD", "THRUNNING", f"pid:{SUPERVISOR} tid:1 priority:40 policy:1")

    def event(self, cls, name, rest=""):
        self.t += 0x10
        self.kev.append(f"t:0x{self.t:x} CPU:00 {cls:<16}:{name:<19}{rest}")

    def buffer(self, sequence):
        self.event("CONTROL", "BUFFER", f"sequence = {sequence}, num_events = 100")
        self.kev.append("")

    def _receive(self, rcvid, word0, word1, pid):
        self.event("KER_EXIT", "MSG_RECEIVEV/14")
        self.kev += [f"                     rcvid:0x{rcvid:08x}",
                     f'                   rmsg[0]:"" (0x{word0:08x} 0x{word1:08x} 0x00000000)',
                     "                  info->nd:0",
                     f"                 info->pid:{pid}",
                     "                info->chid:1"]

    def pulse(self, code=1):
        self.event("COMM", "REC_PULSE", f"scoid:0x00010001 pid:{SUPERVISOR}")
        self._receive(0, 0, code, FORCE)  # the info of a pulse is left over from a message
        return self

    def message(self, pid, mtype):
        self.event("COMM", "REC_MESSAGE", f"rcvid:0x00000002 pid:{SUPERVISOR}")
        self._receive(2, mtype, 0, pid)
        return self

    def log(self, kind, number=0, sample=-1):
        self.trace.append(trace_line(kind, number))
        self.times.append(f"{len(self.trace) * 1000} {sample}")

    def tick(self, line):
        self.pulse()
        if line:
            self.log(0)
        return self

    def ask(self, mtype, role=None, pid=None, line=False):
        self.requests.append(f"{len(self.requests) + 1} 0x{mtype:04x}" + (f" {role} {pid}" if role else ""))
        self.message(LAUNCHER, mtype)
        if line:
            self.log(4)
        return self

    def send(self, pid, seq, outcome):
        """outcome None: received by the supervisor, the sender never wrote the answer."""
        self.sent[pid].append(f"S {seq}")
        if outcome is not None:
            self.sent[pid].append(f"A {seq} {outcome} 1" + (" 0" if pid == FORCE else ""))
        self.message(pid, FORCE_MSG if pid == FORCE else COMMAND)
        if outcome == "refused":
            self.refused.append(pid)
        return self

    def force(self, seq, outcome, start=False):
        self.send(FORCE, seq, outcome)
        if start:
            self.trace.append("R")
            self.times.append("R")
        if outcome in ("run", None):
            self.log(3, 0, seq)
        return self

    def command(self, seq, outcome, pid=PRODUCER):
        self.send(pid, seq, outcome)
        if outcome == "run":
            self.log(1, seq)
        return self

    def files(self):
        said = "".join(f"supervisor    1.000 ms  REFUSED command from pid {p}: not the authorized sender\n"
                       for p in self.refused)
        out = {
            f"{NAME}.kev.txt": "\n".join(self.kev) + "\n",
            f"{NAME}.pids": (f"launcher {LAUNCHER} -\nsupervisor {SUPERVISOR} -\n"
                             f"force_fixture {FORCE} {NAME}.force.1.sent\n"
                             f"producer {PRODUCER} {NAME}.producer.1.sent\n"
                             f"producer {ROGUE} {NAME}.producer.2.sent\n"),
            f"{NAME}.requests": "\n".join(self.requests) + "\n",
            f"{NAME}.trace": "\n".join(self.trace) + "\n",
            f"{NAME}.times": "\n".join(self.times) + "\n",
            f"{NAME}.force.1.sent": "\n".join(self.sent[FORCE]) + "\n",
            f"{NAME}.producer.1.sent": "\n".join(self.sent[PRODUCER]) + "\n",
            f"{NAME}.producer.2.sent": "\n".join(self.sent[ROGUE]) + "\n",
            "transcript.txt": f"# header\n\nscenario === {NAME} ===\n{said}scenario === {NAME}: PASS ===\n",
        }
        return out


def scene(middle=None):
    """Two runs with every row of the mapping table; `middle` adds receives inside run 1."""
    s = Scene()
    s.message(LAUNCHER, CONNECT).ask(STATUS)                    # marker 1
    s.tick(False).ask(AUTHORIZE, "force", FORCE)
    s.message(FORCE, CONNECT).force(1, "waiting").force(2, "run", start=True)
    s.tick(True).ask(AUTHORIZE, "producer", PRODUCER, line=True)
    s.message(PRODUCER, CONNECT).command(1, "run").tick(True)
    s.message(ROGUE, CONNECT).command(1, "refused", ROGUE).ask(EVENTS).ask(STATUS)
    if middle:
        middle(s)
    s.tick(True).force(3, "run").command(2, "run")
    s.ask(RESTART).tick(False).command(3, "norun").force(4, "waiting")
    s.force(5, "run", start=True).tick(True).command(4, "run").pulse(0xDF).tick(True)
    s.force(6, None)                                            # killed mid-send, but received
    s.ask(QUIT)                                                 # marker 2
    return s


def run(tmp_path, files):
    for name, text in files.items():
        (tmp_path / name).write_text(text)
    p = subprocess.run([sys.executable, str(SCRIPT), str(tmp_path), NAME], capture_output=True, text=True)
    return p.returncode, p.stdout


def damage(files, edit):
    for suffix in ("trace", "times"):
        lines = files[f"{NAME}.{suffix}"].splitlines()
        edit(lines)
        files[f"{NAME}.{suffix}"] = "\n".join(lines) + "\n"
    return files


def test_agrees(tmp_path):
    code, out = run(tmp_path, scene().files())
    assert code == 0, out
    assert out.startswith("kernel order agrees: 29 receives, 13 lines, 0 lost buffers"), out


def test_line_deleted(tmp_path):
    # Line 3 is the first tick of run 1.
    code, out = run(tmp_path, damage(scene().files(), lambda lines: lines.pop(2)))
    assert code == 1
    assert "log line 3: the kernel order expects tick, the log has replace-session" in out


def test_two_lines_swapped(tmp_path):
    def swap(lines):
        lines[4], lines[5] = lines[5], lines[4]  # command 1 and the tick after it
    code, out = run(tmp_path, damage(scene().files(), swap))
    assert code == 1
    assert "log line 5: the kernel order expects command 1, the log has tick" in out


def test_tail_truncated(tmp_path):
    def cut(lines):
        del lines[-3:]
    code, out = run(tmp_path, damage(scene().files(), cut))
    assert code == 1
    assert "the log has nothing (end)" in out and "expected 15 lines, log has 12" in out


def test_lost_buffer(tmp_path):
    code, out = run(tmp_path, scene(lambda s: s.buffer(3)).files())
    assert code == 1
    assert "1 lost trace buffer(s)" in out


def test_dropped_events(tmp_path):
    code, out = run(tmp_path, scene(lambda s: s.event("CONTROL", "DROPPED", "dropped_events = 7")).files())
    assert code == 1
    assert "lost trace buffer(s)" in out


def test_missing_marker(tmp_path):
    # The capture ends before the quit request was received.
    files = scene().files()
    text = files[f"{NAME}.kev.txt"]
    files[f"{NAME}.kev.txt"] = text[:text.rindex("t:0x", 0, text.rindex("REC_MESSAGE"))]
    code, out = run(tmp_path, files)
    assert code == 1
    assert "marker 2 (the launcher's quit request) is not in the capture" in out


def test_missing_first_marker(tmp_path):
    # Tracing began after the first status request: the launcher recorded one request more.
    files = scene().files()
    files[f"{NAME}.requests"] = "1 0x5305\n" + "".join(
        f"{n + 2} {line.split(' ', 1)[1]}\n" for n, line in enumerate(files[f"{NAME}.requests"].splitlines()))
    code, out = run(tmp_path, files)
    assert code == 1
    assert "kernel order DISAGREES" in out and "launcher" in out


def test_unknown_pid(tmp_path):
    code, out = run(tmp_path, scene(lambda s: s.message(77, COMMAND)).files())
    assert code == 1
    assert "message from pid 77, which is not in the pids file" in out


def test_tick_line_outside_a_run(tmp_path):
    # A tick line between the restart and the start of run 2; the kernel shows a tick there,
    # but no run was on.
    def add(lines):
        at = lines.index("R", 1)
        lines.insert(at, lines[2])
    code, out = run(tmp_path, damage(scene().files(), add))
    assert code == 1
    assert "the kernel order expects run start (R), the log has tick" in out


def test_unclassified_pulse(tmp_path):
    code, out = run(tmp_path, scene(lambda s: s.pulse(0x05)).files())
    assert code == 1
    assert "pulse with code 0x05 is neither the tick nor a disconnect" in out


def test_refused_line_missing_from_transcript(tmp_path):
    files = scene().files()
    files["transcript.txt"] = files["transcript.txt"].replace("REFUSED", "refused")
    code, out = run(tmp_path, files)
    assert code == 1
    assert "refused: kernel order has 1 refused receives, the transcript 0 REFUSED lines" in out


def test_incomplete_log(tmp_path):
    code, out = run(tmp_path, damage(scene().files(), lambda lines: lines.append("INCOMPLETE")))
    assert code == 1
    assert "INCOMPLETE" in out
