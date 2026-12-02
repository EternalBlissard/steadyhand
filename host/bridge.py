#!/usr/bin/env python3
"""Bridge: hand-sim's telemetry lines in, dashboard frames out.

    bridge.py [--telemetry-port 9200] [--http-port 8600] [--source RecordedEmg|Fixture]

Listens on 127.0.0.1 for the telemetry connection of hand-sim (hand-sim/telemetry.h), serves
host/dashboard.html and pushes frames to it as server-sent events. Port 0 picks a free port.
The first two lines on stdout are

    telemetry 127.0.0.1:<port>
    page http://127.0.0.1:<port>/?live=1

Telemetry side. One connection at a time; a new one replaces the old. Nothing is ever written
to it. A line that is not a v1 object with the keys of telemetry.h, or whose "seq" is not above
the last one of the same connection, is counted ("bad") and dropped.

HTTP side. GET / and /dashboard.html give the page, GET /stream the event stream. Nothing
else is served and no request changes the bridge's state.

Frame, v1 of the bridge-to-page contract (one "data:" line of JSON):

    {"v":1,"connected":true,"replay":false,"source":"RecordedEmg",
     "sim":{"seq":N,"runId":N,"run":"WaitingForForce|Running|Failed","joints":[5],
            "targets":[5],"force":N,"limit":N,"driven":bool,"object":N|null},
     "sup":null,"gaps":N,"bad":N}

  sim    the simulator's own values from the newest line; "run" spelled as in
         common/messages.h
  sup    the place for the supervisor's status. The bridge has none yet, so it is null. Mode,
         prediction and fail reason are never derived from telemetry.
  gaps   lines missing beyond the alternate "seq" that hand-sim leaves out by design (a jump
         of more than 2), counted since the bridge started
  bad    lines dropped since the bridge started

A frame goes out at most once per 50 ms per page client, and only when a line came since that
client's last frame: the newest line wins and nothing queues. With no new line the stream
carries only the comment ": idle" once a second. When the telemetry connection ends, and to
every new page client while there is none, the stream carries {"v":1,"connected":false}. A page
client that connects while telemetry is connected gets its first frame with the next line.

Each page client is served by its own thread from the one newest line, so a client that does
not read loses frames and delays neither the telemetry reader nor another client.

Standard library only.
"""
import argparse
import json
import select
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

PAGE = Path(__file__).resolve().parent / "dashboard.html"

KEYS = ("v", "seq", "tNs", "runId", "run", "gen", "echo", "joints", "targets", "force", "limit",
        "driven", "object", "skipped", "refused")
COUNTERS = ("seq", "tNs", "runId", "gen", "echo", "force", "limit", "skipped", "refused")
RUN_NAMES = {"Waiting": "WaitingForForce", "Running": "Running", "Failed": "Failed"}
SOURCES = ("RecordedEmg", "Fixture")

FRAME_MIN_S = 0.050      # at most one frame per this time and client
IDLE_S = 1.0             # a comment goes out after this long without anything else
CLIENT_SEND_TIMEOUT_S = 5.0
LINE_LIMIT = 4096        # an unfinished line longer than this is dropped (kLineMax is 400)

DOWN = b'data: {"v":1,"connected":false}\n\n'
IDLE = b": idle\n\n"


def is_count(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def parse_line(text, last_seq):
    """The telemetry line as a dict, or None when it is not acceptable."""
    try:
        line = json.loads(text)
    except ValueError:
        return None
    if not isinstance(line, dict) or set(line) != set(KEYS) or line["v"] != 1:
        return None
    if not all(is_count(line[key]) for key in COUNTERS) or line["run"] not in RUN_NAMES:
        return None
    for key in ("joints", "targets"):
        value = line[key]
        if not (isinstance(value, list) and len(value) == 5 and all(is_count(v) for v in value)):
            return None
    if not isinstance(line["driven"], bool):
        return None
    if line["object"] is not None and not is_count(line["object"]):
        return None
    if last_seq is not None and line["seq"] <= last_seq:
        return None
    return line


def missing_lines(last_seq, seq):
    """Lines not seen between two accepted ones, beyond the alternate seq left out by design."""
    if last_seq is None or seq - last_seq <= 2:
        return 0
    return (seq - last_seq - 1) // 2


def make_frame(line, source, gaps, bad):
    return {
        "v": 1, "connected": True, "replay": False, "source": source,
        "sim": {"seq": line["seq"], "runId": line["runId"], "run": RUN_NAMES[line["run"]],
                "joints": line["joints"], "targets": line["targets"], "force": line["force"],
                "limit": line["limit"], "driven": line["driven"], "object": line["object"]},
        "sup": None, "gaps": gaps, "bad": bad,
    }


class Client:
    """What one page client has been sent so far."""

    def __init__(self, version, drops):
        self.version = version
        self.drops = drops
        self.next_ok = 0.0


class Feed:
    """The newest accepted line and the counters, shared by the telemetry reader and the
    page clients. Everything is guarded by `changed`."""

    def __init__(self, source):
        self.changed = threading.Condition()
        self.source = source
        self.connected = False
        self.drops = 0          # telemetry connections that ended
        self.line = None
        self.version = 0        # accepted lines so far
        self.fresh_from = 0     # `version` when the current connection opened
        self.last_seq = None
        self.gaps = 0
        self.bad = 0

    def opened(self):
        """A telemetry connection opened (or replaced the one before)."""
        with self.changed:
            self.connected = True
            self.last_seq = None    # seq rises within one connection; a new hand-sim starts again
            self.fresh_from = self.version
            self.changed.notify_all()

    def closed(self):
        with self.changed:
            self.connected = False
            self.drops += 1
            self.changed.notify_all()

    def reject(self):
        with self.changed:
            self.bad += 1

    def take(self, text):
        """One complete line. True when it was accepted."""
        with self.changed:
            line = parse_line(text, self.last_seq)
            if line is None:
                self.bad += 1
                return False
            self.gaps += missing_lines(self.last_seq, line["seq"])
            self.last_seq = line["seq"]
            self.line = line
            self.version += 1
            self.changed.notify_all()
            return True

    def frame(self):
        with self.changed:
            return None if self.line is None else make_frame(self.line, self.source, self.gaps, self.bad)

    def client(self):
        with self.changed:
            return Client(self.version, self.drops if self.connected else self.drops - 1)

    def wait(self, client, clock=time.monotonic):
        """Blocks until `client` is owed something and returns the bytes for its stream."""
        with self.changed:
            idle_at = clock() + IDLE_S
            while True:
                now = clock()
                if client.drops != self.drops:
                    client.drops = self.drops
                    return DOWN
                until = idle_at
                if self.connected and self.version > max(client.version, self.fresh_from):
                    if now >= client.next_ok:
                        client.version = self.version
                        client.next_ok = now + FRAME_MIN_S
                        frame = make_frame(self.line, self.source, self.gaps, self.bad)
                        return b"data: " + json.dumps(frame, separators=(",", ":")).encode() + b"\n\n"
                    until = min(until, client.next_ok)
                if now >= idle_at:
                    return IDLE
                self.changed.wait(until - now)


def telemetry_loop(server, feed):
    """Accepts and reads telemetry connections for ever. Never sends."""
    conn = None
    pending = b""
    while True:
        ready, _, _ = select.select([server] + ([conn] if conn else []), [], [])
        if server in ready:
            new, _ = server.accept()
            if conn is not None:
                conn.close()
            conn, pending = new, b""
            feed.opened()
            continue
        try:
            data = conn.recv(65536)
        except OSError:
            data = b""
        if not data:
            conn.close()
            conn = None
            feed.closed()
            continue
        pending += data
        *whole, pending = pending.split(b"\n")
        for raw in whole:
            feed.take(raw.decode("utf-8", "replace"))
        if len(pending) > LINE_LIMIT:
            pending = b""
            feed.reject()


def make_handler(feed):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path in ("/", "/dashboard.html"):
                self.page()
            elif path == "/stream":
                self.stream()
            else:
                self.send_error(404)

        def page(self):
            try:
                body = PAGE.read_bytes()
            except OSError:
                self.send_error(500)
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def stream(self):
            self.close_connection = True
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "close")
            self.end_headers()
            self.connection.settimeout(CLIENT_SEND_TIMEOUT_S)
            client = feed.client()
            try:
                while True:
                    self.wfile.write(feed.wait(client))
                    self.wfile.flush()
            except OSError:
                pass    # the client went away or stopped reading

        def log_message(self, *args):
            pass

    return Handler


class HttpServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main(argv=None):
    parser = argparse.ArgumentParser(description="hand-sim telemetry to the dashboard page")
    parser.add_argument("--telemetry-port", type=int, default=9200)
    parser.add_argument("--http-port", type=int, default=8600)
    parser.add_argument("--source", choices=SOURCES, default="RecordedEmg",
                        help="what feeds the pipeline in the guest; shown in the page's source bar")
    args = parser.parse_args(argv)

    telemetry = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    telemetry.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        telemetry.bind(("127.0.0.1", args.telemetry_port))
        telemetry.listen(4)
        feed = Feed(args.source)
        http = HttpServer(("127.0.0.1", args.http_port), make_handler(feed))
    except OSError as error:
        print(f"bridge: cannot listen: {error}", file=sys.stderr)
        return 1

    print(f"telemetry 127.0.0.1:{telemetry.getsockname()[1]}")
    print(f"page http://127.0.0.1:{http.server_address[1]}/?live=1", flush=True)
    threading.Thread(target=telemetry_loop, args=(telemetry, feed), daemon=True).start()
    try:
        http.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
