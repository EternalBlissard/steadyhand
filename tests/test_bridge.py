"""host/bridge.py: line checks and frame building as plain functions, then the bridge as a
process on free ports with a telemetry sender and page clients over real sockets."""
import json
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "host"))

import bridge  # noqa: E402


def line(seq, **over):
    """A telemetry line as hand-sim writes it (hand-sim/telemetry.h)."""
    fields = {"v": 1, "seq": seq, "tNs": seq * 10_000_000, "runId": 1, "run": "Running", "gen": 3,
              "echo": 1, "joints": [0, 0, 0, 0, 0], "targets": [0, 0, 0, 0, 0], "force": 0,
              "limit": 300, "driven": False, "object": 500, "skipped": 0, "refused": 0}
    fields.update(over)
    return json.dumps(fields, separators=(",", ":"))


# Plain functions.

def test_good_line_becomes_a_frame_with_run_respelled():
    parsed = bridge.parse_line(line(7, run="Waiting", runId=0, joints=[1, 2, 3, 4, 5], force=42,
                                    driven=True, object=None, skipped=2), None)
    assert parsed is not None
    frame = bridge.make_frame(parsed, "RecordedEmg", 1)
    assert frame == {
        "v": 1, "connected": True, "replay": False, "source": "RecordedEmg",
        "sim": {"seq": 7, "runId": 0, "run": "WaitingForForce", "joints": [1, 2, 3, 4, 5],
                "targets": [0, 0, 0, 0, 0], "force": 42, "limit": 300, "driven": True, "object": None},
        "sup": None, "skipped": 2, "bad": 1,
    }
    assert bridge.make_frame(bridge.parse_line(line(8, run="Failed"), 7), "Fixture", 0)["sim"]["run"] == "Failed"


@pytest.mark.parametrize("text", [
    "{not json",
    "[1,2,3]",
    "",
    line(1, v=2),
    line(1, run="Stopped"),
    line(1, joints=[0, 0, 0, 0]),
    line(1, force=-1),
    line(1, driven=1),
    line(1, object="x"),
    json.dumps({k: v for k, v in json.loads(line(1)).items() if k != "limit"}),
    json.dumps({**json.loads(line(1)), "extra": 0}),
])
def test_bad_line_is_counted_and_gives_no_frame(text):
    feed = bridge.Feed("RecordedEmg")
    assert feed.take(text) is False
    assert (feed.bad, feed.version, feed.frame()) == (1, 0, None)


def test_repeated_or_lower_seq_is_dropped():
    feed = bridge.Feed("RecordedEmg")
    assert feed.take(line(5, force=1))
    assert not feed.take(line(5, force=2))
    assert not feed.take(line(4, force=3))
    assert (feed.bad, feed.version) == (2, 1)
    assert feed.frame()["sim"]["force"] == 1
    assert feed.frame()["bad"] == 2


def test_a_jump_in_seq_is_not_counted_as_loss_and_skipped_is_hand_sims_own():
    feed = bridge.Feed("RecordedEmg")
    for seq in (1, 3, 5, 11, 12):
        assert feed.take(line(seq))
    assert feed.frame()["skipped"] == 0 and feed.frame()["bad"] == 0
    assert "gaps" not in feed.frame()
    assert feed.take(line(14, skipped=3))
    assert feed.frame()["skipped"] == 3


def test_seq_starts_again_with_a_new_connection():
    feed = bridge.Feed("RecordedEmg")
    feed.opened()
    assert feed.take(line(500))
    feed.closed()
    feed.opened()
    assert feed.take(line(1))
    assert feed.bad == 0


# The bridge as a process.

class Page:
    """A page client: GET /stream on a raw socket, items collected by a thread."""

    def __init__(self, port, read=True):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sock.sendall(b"GET /stream HTTP/1.1\r\nHost: test\r\nAccept: text/event-stream\r\n\r\n")
        self.items = []     # (arrival time, frame dict) or (arrival time, comment text)
        self.head = None
        self.lock = threading.Lock()
        if read:
            threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        data = b""
        self.sock.settimeout(None)
        while True:
            try:
                chunk = self.sock.recv(65536)
            except OSError:
                return
            if not chunk:
                return
            data += chunk
            if self.head is None:
                if b"\r\n\r\n" not in data:
                    continue
                head, data = data.split(b"\r\n\r\n", 1)
                self.head = head.decode()
            *blocks, data = data.split(b"\n\n")
            now = time.monotonic()
            with self.lock:
                for block in blocks:
                    text = block.decode()
                    self.items.append((now, json.loads(text[6:]) if text.startswith("data: ") else text))

    def frames(self):
        with self.lock:
            return [item for _, item in self.items if isinstance(item, dict)]

    def comments(self):
        with self.lock:
            return [item for _, item in self.items if isinstance(item, str)]

    def wait_for(self, test, seconds=5.0):
        until = time.monotonic() + seconds
        while time.monotonic() < until:
            if test():
                return True
            time.sleep(0.01)
        return test()

    def close(self):
        self.sock.close()


class Running:
    def __init__(self, proc, telemetry_port, http_port):
        self.proc = proc
        self.telemetry_port = telemetry_port
        self.http_port = http_port
        self.opened = []

    def sender(self):
        sock = socket.create_connection(("127.0.0.1", self.telemetry_port), timeout=5)
        self.opened.append(sock)
        return sock

    def page(self, read=True):
        page = Page(self.http_port, read)
        self.opened.append(page)
        return page


@pytest.fixture
def running():
    proc = subprocess.Popen([sys.executable, str(ROOT / "host" / "bridge.py"), "--telemetry-port", "0",
                             "--http-port", "0"], stdout=subprocess.PIPE, text=True)
    try:
        first, second = proc.stdout.readline().split(), proc.stdout.readline().split()
        assert first[0] == "telemetry" and second[0] == "page", (first, second)
        assert first[1].startswith("127.0.0.1:")
        assert second[1].startswith("http://127.0.0.1:") and second[1].endswith("/?live=1")
        run = Running(proc, int(first[1].rsplit(":", 1)[1]), int(second[1].split(":")[2].split("/")[0]))
        yield run
        for thing in run.opened:
            thing.close()
    finally:
        proc.kill()
        proc.wait()


def send(sock, *lines):
    sock.sendall("".join(text + "\n" for text in lines).encode())


def test_burst_gives_few_frames_and_the_last_line_wins(running):
    sender = running.sender()
    time.sleep(0.1)                 # the bridge has taken the telemetry connection
    page = running.page()
    assert page.wait_for(lambda: page.head is not None)
    time.sleep(0.1)
    for burst in range(5):          # 100 lines in about 80 ms
        send(sender, *(line(burst * 20 + i + 1, force=burst * 20 + i + 1) for i in range(20)))
        if burst < 4:
            time.sleep(0.02)
    assert page.wait_for(lambda: any(f["sim"]["seq"] == 100 for f in page.frames() if f["connected"]))
    time.sleep(0.2)                 # nothing more may follow
    frames = page.frames()
    assert all(f["connected"] for f in frames)
    assert 1 <= len(frames) <= 3
    assert frames[-1]["sim"]["seq"] == 100 and frames[-1]["sim"]["force"] == 100
    assert [f["sim"]["seq"] for f in frames] == sorted(f["sim"]["seq"] for f in frames)
    assert "text/event-stream" in page.head
    with page.lock:
        times = [at for at, item in page.items if isinstance(item, dict)]
    assert all(b - a >= 0.03 for a, b in zip(times, times[1:]))    # 50 ms apart, less reader jitter


def test_silence_gives_idle_comments_and_no_frame(running):
    sender = running.sender()
    time.sleep(0.1)
    page = running.page()
    assert page.wait_for(lambda: page.head is not None)
    time.sleep(0.1)
    send(sender, line(1))
    assert page.wait_for(lambda: len(page.frames()) == 1)
    time.sleep(2.3)
    assert len(page.frames()) == 1
    assert page.comments() and set(page.comments()) == {": idle"}
    assert 1 <= len(page.comments()) <= 3


def test_no_telemetry_is_told_to_a_new_page_client(running):
    page = running.page()
    assert page.wait_for(lambda: page.frames() == [{"v": 1, "connected": False}])
    time.sleep(1.3)
    assert page.frames() == [{"v": 1, "connected": False}]      # said once, then only idle
    assert ": idle" in page.comments()


def test_sender_close_then_a_second_sender(running):
    page = running.page()
    assert page.wait_for(lambda: len(page.frames()) == 1)       # connected: false at the start
    first = running.sender()
    time.sleep(0.1)
    send(first, line(900, force=9))
    assert page.wait_for(lambda: len(page.frames()) == 2)
    assert page.frames()[1]["sim"]["seq"] == 900
    first.close()
    assert page.wait_for(lambda: len(page.frames()) == 3)
    assert page.frames()[2] == {"v": 1, "connected": False}

    second = running.sender()       # a new hand-sim: seq starts again
    time.sleep(0.1)
    assert len(page.frames()) == 3  # the old line is not sent again as if it were new
    send(second, line(1, force=5))
    assert page.wait_for(lambda: len(page.frames()) == 4)
    last = page.frames()[3]
    assert last["connected"] and last["sim"]["seq"] == 1 and last["sim"]["force"] == 5
    assert (last["bad"], last["skipped"]) == (0, 0)

    late = running.page()           # connects while telemetry is up: first frame with the next line
    assert late.wait_for(lambda: late.head is not None)
    time.sleep(0.2)
    assert late.frames() == []
    send(second, line(3))
    assert late.wait_for(lambda: len(late.frames()) == 1)
    assert late.frames()[0]["sim"]["seq"] == 3


def test_a_new_telemetry_connection_replaces_the_old(running):
    page = running.page()
    first = running.sender()
    time.sleep(0.1)
    send(first, line(1))
    second = running.sender()
    time.sleep(0.1)
    send(second, line(1, force=77))
    assert page.wait_for(lambda: any(f.get("sim", {}).get("force") == 77 for f in page.frames()))
    first.settimeout(2)
    assert first.recv(16) == b""    # closed by the bridge, nothing sent first


def test_client_that_never_reads_does_not_stop_another(running):
    deaf = running.page(read=False)
    page = running.page()
    sender = running.sender()
    time.sleep(0.1)
    until = time.monotonic() + 0.6
    seq = 0
    while time.monotonic() < until:
        seq += 1
        send(sender, line(seq, joints=[seq % 900] * 5))
        time.sleep(0.005)
    assert page.wait_for(lambda: any(f.get("sim", {}).get("seq") == seq for f in page.frames()))
    assert len([f for f in page.frames() if f["connected"]]) >= 5
    assert deaf.sock.fileno() >= 0


def test_bridge_sends_nothing_to_the_telemetry_socket(running):
    page = running.page()
    sender = running.sender()
    time.sleep(0.1)
    send(sender, line(1), "garbage", line(1), line(3))
    assert page.wait_for(lambda: any(f.get("sim", {}).get("seq") == 3 for f in page.frames()))
    assert page.frames()[-1]["bad"] == 2
    sender.settimeout(0.5)
    with pytest.raises(socket.timeout):
        sender.recv(16)


def test_only_the_page_and_the_stream_are_served(running):
    base = f"http://127.0.0.1:{running.http_port}"
    want = (ROOT / "host" / "dashboard.html").read_bytes()
    for path in ("/", "/dashboard.html", "/?live=1"):
        with urllib.request.urlopen(base + path, timeout=5) as reply:
            assert reply.read() == want
    for path in ("/bridge.py", "/../Makefile", "/stream/x"):
        with pytest.raises(urllib.error.HTTPError) as error:
            urllib.request.urlopen(base + path, timeout=5)
        assert error.value.code == 404
    with pytest.raises(urllib.error.HTTPError) as error:
        urllib.request.urlopen(urllib.request.Request(base + "/", data=b"x", method="POST"), timeout=5)
    assert error.value.code == 501
