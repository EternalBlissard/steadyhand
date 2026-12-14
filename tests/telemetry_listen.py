#!/usr/bin/env python3
"""Listen for hand-sim's telemetry lines and check them. A test tool, not the bridge.

    telemetry_listen.py <port> <seconds> [<stamp file>]

Listens on 127.0.0.1:<port> for <seconds>, accepting one connection after another (hand-sim
connects again after it lost one). Every complete line must be a JSON object with exactly
the keys of hand-sim/telemetry.h, in that order, and "seq" must rise from line to line,
across connections too. Bytes after the last '\\n' of a connection are an unfinished line and
are counted, not checked. Nothing is ever written to a connection.

Prints every line, then a summary: lines, connections, gaps in seq, whether the joints left
the rest pose, and the last line. Exit status 1 on a bad line or when no line came, 2 on a
usage error. Standard library only.

With a stamp file (qnx/measure.sh, tests/host_gaps.py): one line per complete telemetry line,
in the order they are printed,

    <host time.monotonic_ns()> <connection number> <seq>

The time is read once after the recv() that completed the line, so every line a recv()
completed carries the same stamp; <seq> is the digits after the line's first `"seq":`, or `-`.
Both outputs are then flushed after every recv(), so a listener that is killed leaves as many
stamps as printed lines. The checks, the printed lines and the exit status are the same with
and without it. Arrival times on the host of lines from a QEMU guest on a laptop, never
hardware figures.
"""
import json
import re
import socket
import sys
import time

KEYS = ["v", "seq", "tNs", "runId", "run", "gen", "echo", "joints", "targets", "force", "limit",
        "driven", "object", "skipped", "refused"]
RUNS = ("Waiting", "Running", "Failed")
COUNTERS = ("seq", "tNs", "runId", "gen", "echo", "force", "limit", "skipped", "refused")


def is_count(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def problem(text, last_seq):
    """Why this line is not acceptable, or None."""
    try:
        line = json.loads(text)
    except ValueError as error:
        return f"not JSON ({error})"
    if not isinstance(line, dict) or list(line.keys()) != KEYS:
        return "keys are not exactly " + ",".join(KEYS)
    if line["v"] != 1:
        return f"version {line['v']!r}"
    for key in COUNTERS:
        if not is_count(line[key]):
            return f"{key} is not a non-negative integer"
    if line["run"] not in RUNS:
        return f"run {line['run']!r}"
    for key in ("joints", "targets"):
        if not (isinstance(line[key], list) and len(line[key]) == 5 and all(is_count(v) for v in line[key])):
            return f"{key} is not five non-negative integers"
    if not isinstance(line["driven"], bool):
        return "driven is not true or false"
    if line["object"] is not None and not is_count(line["object"]):
        return "object is neither null nor a non-negative integer"
    if last_seq is not None and line["seq"] <= last_seq:
        return f"seq {line['seq']} after {last_seq}"
    return None


def main(argv):
    if len(argv) not in (3, 4):
        print(__doc__.strip().split("\n\n")[1].strip(), file=sys.stderr)
        return 2
    try:
        port, seconds = int(argv[1]), float(argv[2])
    except ValueError:
        print("telemetry_listen: port and seconds must be numbers", file=sys.stderr)
        return 2

    stamps = open(argv[3], "w") if len(argv) == 4 else None

    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("127.0.0.1", port))
    server.listen(4)
    until = time.monotonic() + seconds

    lines = connections = gaps = missed = unfinished = 0
    last_seq = None
    last_text = None
    bad = []
    moved = False
    while time.monotonic() < until:
        server.settimeout(max(0.01, until - time.monotonic()))
        try:
            conn, _ = server.accept()
        except socket.timeout:
            break
        connections += 1
        pending = b""
        with conn:
            while time.monotonic() < until:
                conn.settimeout(max(0.01, until - time.monotonic()))
                try:
                    data = conn.recv(65536)
                except socket.timeout:
                    break
                except OSError:
                    data = b""
                if not data:
                    break
                arrived = time.monotonic_ns() if stamps is not None else None
                pending += data
                *whole, pending = pending.split(b"\n")
                for raw in whole:
                    text = raw.decode("utf-8", "replace")
                    print(text)
                    if stamps is not None:
                        seq = re.search(r'"seq":(\d+)', text)
                        stamps.write(f"{arrived} {connections} {seq.group(1) if seq else '-'}\n")
                    lines += 1
                    why = problem(text, last_seq)
                    if why is not None:
                        bad.append((lines, why))
                        continue
                    line = json.loads(text)
                    if last_seq is not None and line["seq"] != last_seq + 1:
                        gaps += 1
                        missed += line["seq"] - last_seq - 1
                    last_seq = line["seq"]
                    last_text = text
                    moved = moved or any(j != 0 for j in line["joints"])
                if stamps is not None:
                    sys.stdout.flush()
                    stamps.flush()
        if pending:
            unfinished += 1
    server.close()
    if stamps is not None:
        stamps.close()

    print(f"telemetry_listen: {lines} line(s) on {connections} connection(s); {gaps} gap(s) in seq, "
          f"{missed} sample(s) not seen; {unfinished} unfinished line(s) at a connection's end; "
          f"joints {'left' if moved else 'never left'} the rest pose")
    print(f"telemetry_listen: last line: {last_text if last_text is not None else '(none)'}")
    for number, why in bad[:10]:
        print(f"telemetry_listen: BAD line {number}: {why}")
    if bad or lines == 0:
        print(f"telemetry_listen: FAIL ({len(bad)} bad line(s), {lines} line(s))")
        return 1
    print("telemetry_listen: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
