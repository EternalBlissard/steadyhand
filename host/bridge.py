#!/usr/bin/env python3
"""Bridge: hand-sim's telemetry lines and the launcher's status lines in, dashboard frames out.

    bridge.py [--telemetry-port 9200] [--http-port 8600] [--source RecordedEmg|Fixture]
              [--launcher-lines -] [--restart-command "<program> [argument ...]"]
              [--fault-command "<program> [argument ...]"] [--record FILE]
    bridge.py --replay FILE [--http-port 8600]

Listens on 127.0.0.1 for the telemetry connection of hand-sim (hand-sim/telemetry.h), serves
host/dashboard.html and pushes frames to it as server-sent events. Port 0 picks a free port.
The first two lines on stdout are

    telemetry 127.0.0.1:<port>
    page http://127.0.0.1:<port>/?live=1

Telemetry side. One connection at a time; a new one replaces the old. Nothing is ever written
to it. A line that is not a v1 object with the keys of telemetry.h, or whose "seq" is not above
the last one of the same connection, is counted ("bad") and dropped. So is an unfinished line
longer than 4096 bytes.

Launcher side, with --launcher-lines -: the stdout of `launcher -s` on the bridge's stdin, read
by a thread that only reads. Lines starting "@status " or "@events " (launcher/status_lines.h)
are taken; a line starting "@" that is not acceptable is counted ("bad") and dropped; every
other line goes to the bridge's stderr unchanged. Nothing is ever written to the launcher. At
the end of the input the last status stays and ages.

Dropped lines. The first 8 lines dropped since the bridge started, telemetry and "@" lines
together, are each reported as one line on the bridge's stderr:

    bridge: dropped telemetry line (bad 3): seq 41 not above 41: '{"v":1,"seq":41,...' (cut, 212 chars)

with the value of "bad" after the drop, the reason, and at most the first 200 characters of the
line, escaped, with its whole length when it was cut. The ninth drop gives one line saying that
further drops are only counted; after that nothing more is written about drops.

HTTP side. GET / and /dashboard.html give the page, GET /stream the event stream, POST /restart
asks for a restart and POST /fault/<name> for one of five faults (both below). Nothing else is
served and no other request changes the bridge's state.

Restart. POST /restart with the body {"runId":N} (at most 64 bytes, N a count) is the page's
"Restart simulated trial" for the run the button was pressed on. An Origin header, when there
is one, must be the address the request itself was sent to (its Host header), and that address
must be 127.0.0.1 or localhost with a port: the page as this bridge served it, also when the
browser reached it through a forwarded port of this machine. The answer is JSON,
{"sent":bool,"reason":"..."}:

  202  the restart command was run once and exited 0. Only when --restart-command was given,
       the launcher's output has not ended, the newest status line is at most 1000 ms old,
       its run id is N, its run is Failed, and no restart was sent for N before.
  409  one of these does not hold; "reason" names the first that fails: "no control route",
       "launcher output ended", "no fresh supervisor status", "run N is not the current run",
       "run N is not failed", "restart already sent for run N". Nothing is run.
  400  the body is not as above; 403 a foreign Origin. Nothing is run.
  200  the command was run and the launcher rejected the request: the command's first line
       was "rejected: <text>" and its exit status 1. The answer is
       {"sent":true,"result":"rejected","reason":"<text>"}, the launcher's words as for a
       fault (below); N may be asked for again.
  502  the command could not be started, took longer than 5 s or ended in any other way
       ("restart command failed"); N may be asked for again.

N is only ever compared as a number. The command is the text of --restart-command split into
words once, at the start, and run without a shell, with one word added at its end: N written
again by the bridge from the number (str(int)), never text copied from the request. qnx/run.sh
gives "<path>/qnx/run.sh restart", which runs `faultctl restart N` in the guest over an ssh
session of its own. The bridge still writes nothing to the telemetry socket or to the
launcher's stream. The run ids a restart was sent for are kept as long as the bridge lives, so
a page that connects again, or a second page, cannot send a second restart for the same run.
The rules above are a first filter in code that is not trusted. The launcher decides: it
checks the run id and that the run is Failed against the supervisor's status itself
(launcher/lifecycle.cpp), and sends at most one restart per run id.

Faults. Five routes and no other path under /fault/ (any other: 404, nothing run):

    POST /fault/kill-classifier    {"runId":N,"classifier":N}
    POST /fault/freeze-classifier  {"runId":N,"classifier":N}
    POST /fault/noise              {"runId":N}
    POST /fault/flatline           {"runId":N}
    POST /fault/flood              {"runId":N}

Body and Origin rule as for /restart: exactly these keys, counts, at most 64 bytes. The answer
is JSON, {"sent":bool,"result":"accepted|rejected|no answer|refused","reason":"..."}:

  202  accepted: the command's first line was "accepted" and its exit status 0.
  200  rejected: first line "rejected: <text>", exit status 1, <text> 1 to 80 printable ASCII
       characters. "reason" is <text> unchanged; it is not matched against a list.
  504  no answer: anything else. "reason" is "time limit" (the command was killed after 5 s),
       "command not started", or the command's first line cut to 80 characters, unprintable
       ones as "?" ("exit status N, no output" when there is none). The request may have
       reached the launcher: "sent" is true and the bridge does not say that nothing happened.
  409  refused by the bridge, "sent" false, nothing run; "reason" names the first that fails:
       "telemetry replay", "no control route" (no --fault-command), "launcher output ended",
       "no fresh supervisor status" (older than 1000 ms), "run N is not the current run",
       "run N is not running", for the two classifier routes "no classifier" (the status line
       says 0) and "classifier C is not the current classifier", and "another request is
       waiting for its answer".
  400  the body is not as above; 403 a foreign Origin ("result" is "refused"). Nothing is run.

One at a time. The bridge has at most one fault request open, all five routes and every page
client together, from before its command starts until that command ended or was killed at the
limit. A restart is not counted. Nothing is remembered afterwards: the same fault may be asked
for again.

The command is the text of --fault-command split into words once and run without a shell, its
stdin from nowhere, with words added at its end: the action, from the bridge's own table of
the five names (never text of the request path), then the run id and, for the two classifier
routes, the classifier's number, each written again from the number (str(int)). qnx/run.sh
gives "<path>/qnx/run.sh fault", which runs `faultctl <action> ...` in the guest. At most the
first 200 bytes of the command's stdout are looked at.

Never kept, never sent again. A request is run inside its own POST or not at all: there is no
queue and no retry, nothing is sent when a page client connects or connects again, and nothing
by a timer. A client that goes away before the answer changes nothing: the command ends by
itself and the open request is released. As for a restart these rules are a first filter; the
launcher decides (launcher/lifecycle.cpp, verdict()).

Frame, v1 of the bridge-to-page contract (one "data:" line of JSON):

    {"v":1,"connected":true,"replay":false,"source":"RecordedEmg",
     "sim":{"seq":N,"runId":N,"run":"WaitingForForce|Running|Failed","joints":[5],
            "targets":[5],"force":N,"limit":N,"driven":bool,"object":N|null},
     "sup":null|{"runId":N,"run":"...","failReason":"None|ForceStale|...",
                 "mode":"ACTIVE|HOLD_SAFE|RELAX_SAFE|RECOVERING","target":N,"refused":N,"held":N,
                 "classifier":N,"ageMs":N},
     "skipped":N,"bad":N}

  sim    the simulator's own values from the newest line; "run" spelled as in
         common/messages.h
  sup    the supervisor's status from the newest "@status" line, spelled as the launcher
         spells it; null until the first one. ageMs: bridge clock since that line arrived.
         Mode and fail reason are never derived from telemetry; there is no prediction.
         classifier: the number a kill or freeze request must name, as the launcher gave
         it; 0: there is no classifier now. Never counted or guessed by the bridge.
  source the launcher's, once it sent a status line; --source before that
  skipped  hand-sim's own count from the newest line: snapshots its force loop could not
           hand to its telemetry thread. Since that hand-sim started.
  bad      telemetry lines and "@" lines the bridge dropped since the bridge started; the
           first 8 of them are reported on the bridge's stderr (above)

No loss is inferred from jumps in "seq": hand-sim sends about every second sample, and the two
periods drift against each other, so a jump says nothing by itself.

A frame goes out at most once per 50 ms per page client, and only when a telemetry or status
line came since that client's last frame and the current telemetry connection has given a
line: the newest line wins and nothing queues. With no new line the stream
carries only the comment ": idle" once a second. When the telemetry connection ends, and to
every new page client while there is none, the stream carries {"v":1,"connected":false}. A page
client that connects while telemetry is connected gets its first frame with the next line.

Events. A second kind of message, never held back for pacing and always in order:

    event: events
    data: {"events":[{"at":{"runId":N,"seq":N},"tick":N,"kind":"Step|RunStarted|RunFailed|
           RestartRequested|Refused","code":...,"a":...,"b":...}],
           "lost":{"first":{"runId":N,"seq":N},"last":{...}},"lateMs":N}

  events  entries of "@events" lines with kinds and codes by name: a Step's code as in
          supervisor/step.h ("None" for a mode change without an event) and its a, b as mode
          names (Active, HoldSafe, RelaxSafe, Recovering); a RunFailed's code as FailReason; a
          RestartRequested's code as Run; a Refused's code as the message type (kCommand, ...).
          A number with no name stays a number.
  lost    only when given: the supervisor's own lost range (kEventsLost), or the range of
          entries this page client did not get from the bridge (see below). Never inferred
          from a jump in seq.
  lateMs  only when the batch arrived late. The bridge measures: delay = arrival on its
          monotonic clock - tick * tickMs of the batch's oldest entry; the smallest delay
          among the batches of the last 60 s is the baseline; lateMs = delay - baseline, given
          when above 500. No lateness is measured before a status line gave tickMs.

The bridge holds the newest 4096 items (entries and lost ranges). A new page client first gets
all of them, with the lateness measured when each arrived. A client that fell behind what is
held gets one batch whose "lost" is exactly the range it missed.

Each page client is served by its own thread from the one newest line, so a client that does
not read loses frames and delays neither the readers nor another client.

Recording, with --record FILE. JSON lines, UTF-8, each written and flushed by the thread that
took the input line. A file that exists is never overwritten or appended to: the bridge ends
with a message, status 2. The lines:

    {"rec":1,"kind":"start","wall":"<UTC time>","source":"..."}      first line
    {"t":N,"kind":"frame","frame":{...}}
    {"t":N,"kind":"events","message":{"events":[...],"lost":{...},"lateMs":N}}
    {"t":N,"kind":"mark","what":"telemetry connected|telemetry ended|launcher output ended"}
    {"t":N,"kind":"end"}                                             last line, clean stop only

  t       ms since the start line, bridge monotonic clock
  frame   for every accepted telemetry line and every accepted "@status" line that makes a
          frame due (the telemetry connection is up and has given a line): the v1 frame of
          that moment. This is every frame: a page client, being paced, gets fewer.
  events  for every "@events" line that stored something: its entries as the page takes them,
          with "lost" and "lateMs" only when given, as measured live.
  end     written when the bridge is stopped by SIGTERM or Ctrl-C. A recording without it is
          incomplete: the bridge was killed, or writing failed.

Dropped lines are not recorded; every frame carries "bad". A write error ends the recording
with one line on stderr; the live page goes on.

Replay, with --replay FILE. The bridge opens no telemetry socket and reads no stdin; --record,
--launcher-lines, --restart-command and --fault-command beside --replay end it with status 2. The file is read
whole before the page address is printed. A first line that is not the start line of "rec" 1
ends the bridge with a message, status 2. A later line that is not one of the lines above is
skipped, counted and reported on stderr with its line number (the first 8; then the count);
playing goes on. The first line on stdout is then "replay <FILE>", the second the page line.

Playing starts when the first page client connects and runs once, at the recorded times ("t").
A later client joins where the replay is and first gets the held events, as live. Every frame
goes out as recorded but with "replay":true, paced as live; a recorded "telemetry ended"
gives {"v":1,"connected":false,"replay":true}, as does a new client while the replay has no
telemetry connection. Events go out as recorded, with the recorded "lost" and "lateMs";
nothing is measured again. A replay sends what was recorded: it repairs, reorders and fills
nothing. After the last record has been given the feed holds one closing state and sends it to
every client, and to any client that connects later (after the held events):
{"v":1,"connected":false,"replay":true,"recording":"ended"|"incomplete","recSkipped":N},
"ended" when the last valid record of the file is its end line, else "incomplete". An end
line that is not the last valid record counts as a skipped line. N, the count of lines
load_recording skipped, is also put on every other frame a replay sends when it is above 0.
A live bridge sends none of these keys. After the closing state only ": idle" goes out.

No action in replay. POST /restart and the five fault routes answer 409, reason "telemetry
replay", whatever the body (a foreign Origin is still 403 first); nothing is run. A frame
recorded before "classifier" existed goes out as recorded, without it.

Standard library only.
"""
import argparse
import collections
import json
import os
import select
import shlex
import signal
import socket
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

PAGE = Path(__file__).resolve().parent / "dashboard.html"

# The font files the page names (IBM Plex, SIL OFL 1.1, see host/fonts/OFL.txt). A request is
# only compared with these names; no part of a request path is ever joined into a file path.
FONT_DIR = Path(__file__).resolve().parent / "fonts"
FONTS = {name: FONT_DIR / name for name in (
    "IBMPlexSans-Regular.woff2", "IBMPlexSans-Medium.woff2", "IBMPlexSans-SemiBold.woff2",
    "IBMPlexSans-Bold.woff2", "IBMPlexMono-Regular.woff2", "IBMPlexMono-SemiBold.woff2")}

KEYS = ("v", "seq", "tNs", "runId", "run", "gen", "echo", "joints", "targets", "force", "limit",
        "driven", "object", "skipped", "refused")
COUNTERS = ("seq", "tNs", "runId", "gen", "echo", "force", "limit", "skipped", "refused")
RUN_NAMES = {"Waiting": "WaitingForForce", "Running": "Running", "Failed": "Failed"}
SOURCES = ("RecordedEmg", "Fixture")

FRAME_MIN_S = 0.050      # at most one frame per this time and client
IDLE_S = 1.0             # a comment goes out after this long without anything else
CLIENT_SEND_TIMEOUT_S = 5.0
LINE_LIMIT = 4096        # an unfinished line longer than this is dropped (kLineMax is 400)
REPORT_LIMIT = 8         # dropped lines reported on stderr per bridge process; later ones are only counted
REPORT_CHARS = 200       # at most this much of a dropped line in its report

FRAME_KEYS = ("v", "connected", "replay", "source", "sim", "sup", "skipped", "bad")
MARKS = ("telemetry connected", "telemetry ended", "launcher output ended")

STATUS_KEYS = ("v", "ms", "tickMs", "source", "runId", "run", "failReason", "mode", "target", "refused", "held",
               "classifier")
STATUS_COUNTERS = ("ms", "tickMs", "runId", "target", "refused", "held", "classifier")
EVENTS_KEYS = ("v", "ms", "runId", "run", "more", "lost", "next", "e")
RUNS = ("WaitingForForce", "Running", "Failed")                 # msg::Run
FAIL_REASONS = ("None", "ForceStale", "ForceOrder", "ForceTimestamp", "ForceRange", "ForceMalformed")
SUP_MODES = ("ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING")  # as the launcher prints them
EVENT_KINDS = {1: "Step", 2: "RunStarted", 3: "RunFailed", 4: "RestartRequested", 5: "Refused"}
STEP_EVENTS = ("EnteredHold", "EnteredRelax", "HoldTimeout", "RecoveryStarted", "RecoveryFailed",
               "Recovered", "TargetChanged", "CommandRejected", "SessionReplaced")   # steadyhand::Event
STEP_NO_EVENT = 0xFFFF
STEP_MODES = ("Active", "HoldSafe", "RelaxSafe", "Recovering")  # steadyhand::Mode
MESSAGE_TYPES = {0x5301: "kCommand", 0x5302: "kForce", 0x5303: "kAuthorize", 0x5304: "kRestart",
                 0x5305: "kStatus", 0x5306: "kQuit", 0x5307: "kEvents"}
EVENT_BATCH_MAX = 16     # kEventBatchMax

EVENT_STORE = 4096           # items held for page clients
EVENTS_PER_WAIT = 256        # items one page client is sent at a time
LATE_BASE_WINDOW_MS = 60_000
LATE_AFTER_MS = 500          # chosen value; margin: docs/qemu-timing.md, Limits chosen
LAUNCHER_LINE_LIMIT = 65536  # a launcher line is read in pieces of at most this (kLineMax is 2048)

RESTART_STATUS_MAX_AGE_MS = 1000   # a status older than this allows no restart; chosen value, margin: docs/qemu-timing.md, Limits chosen
RESTART_COMMAND_LIMIT_S = 5.0
RESTART_BODY_MAX = 64

# PROVISIONAL: not chosen from a measurement. The command is killed at this limit; the page's
# own wait for an answer must stay above it.
FAULT_COMMAND_LIMIT_S = 5.0
FAULT_OUTPUT_MAX = 200       # bytes of the command's stdout that are looked at
FAULT_REASON_MAX = 80        # characters of a reason that are passed on
# Request path: (the action word the command gets, the body's keys). The word comes from here.
FAULT_ROUTES = {
    "/fault/kill-classifier": ("kill-classifier", ("runId", "classifier")),
    "/fault/freeze-classifier": ("freeze-classifier", ("runId", "classifier")),
    "/fault/noise": ("noise", ("runId",)),
    "/fault/flatline": ("flatline", ("runId",)),
    "/fault/flood": ("flood", ("runId",)),
}
FAULT_CODES = {"accepted": 202, "rejected": 200, "no answer": 504}

DOWN = b'data: {"v":1,"connected":false}\n\n'
DOWN_REPLAY = b'data: {"v":1,"connected":false,"replay":true}\n\n'
IDLE = b": idle\n\n"


def is_count(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def shown(value):
    """A value of a dropped line for its report: as JSON, ASCII only, cut short."""
    text = json.dumps(value, separators=(",", ":"))
    return text if len(text) <= 40 else text[:40] + "..."


def check_object(text, keys):
    """(the JSON object of `text`, None) when it has exactly `keys` and "v" is 1, else
    (None, why not)."""
    try:
        line = json.loads(text)
    except (ValueError, RecursionError):   # RecursionError: nesting about 1000 levels deep or more
        return None, "not JSON"
    if not isinstance(line, dict):
        return None, "not a JSON object"
    if set(line) != set(keys):
        parts = [word + " " + ", ".join(ascii(key) for key in sorted(names))
                 for word, names in (("missing", set(keys) - set(line)), ("extra", set(line) - set(keys))) if names]
        return None, ("keys differ: " + "; ".join(parts))[:REPORT_CHARS]
    if line["v"] != 1:
        return None, f'"v" is {shown(line["v"])}, not 1'
    return line, None


def check_line(text, last_seq):
    """(the telemetry line as a dict, None), or (None, why it is not acceptable)."""
    line, reason = check_object(text, KEYS)
    if line is None:
        return None, reason
    for key in COUNTERS:
        if not is_count(line[key]):
            return None, f'"{key}" is not a count: {shown(line[key])}'
    # RUN_NAMES is a dict: a list or object here cannot be looked up in it (TypeError), so the
    # type is checked first.
    if not isinstance(line["run"], str) or line["run"] not in RUN_NAMES:
        return None, f'"run" is not one of {", ".join(RUN_NAMES)}: {shown(line["run"])}'
    for key in ("joints", "targets"):
        value = line[key]
        if not (isinstance(value, list) and len(value) == 5 and all(is_count(v) for v in value)):
            return None, f'"{key}" is not five counts: {shown(value)}'
    if not isinstance(line["driven"], bool):
        return None, f'"driven" is not true or false: {shown(line["driven"])}'
    if line["object"] is not None and not is_count(line["object"]):
        return None, f'"object" is not a count or null: {shown(line["object"])}'
    if last_seq is not None and line["seq"] <= last_seq:
        return None, f'seq {line["seq"]} not above {last_seq}'
    return line, None


def parse_line(text, last_seq):
    """The telemetry line as a dict, or None when it is not acceptable."""
    return check_line(text, last_seq)[0]


def check_status(text):
    """(the JSON of an "@status" line as a dict, None), or (None, why it is not acceptable)."""
    line, reason = check_object(text, STATUS_KEYS)
    if line is None:
        return None, reason
    for key in STATUS_COUNTERS:
        if not is_count(line[key]):
            return None, f'"{key}" is not a count: {shown(line[key])}'
    if line["tickMs"] == 0:
        return None, '"tickMs" is 0'
    for key, names in (("source", SOURCES), ("run", RUNS), ("failReason", FAIL_REASONS), ("mode", SUP_MODES)):
        if line[key] not in names:
            return None, f'"{key}" is not one of {", ".join(names)}: {shown(line[key])}'
    return line, None


def parse_status(text):
    """The JSON of an "@status" line as a dict, or None when it is not acceptable."""
    return check_status(text)[0]


def named(names, number):
    """The name for `number`; a number without a name stays a number."""
    if isinstance(names, dict):
        return names.get(number, number)
    return names[number] if number < len(names) else number


def is_cursor(value, length=2):
    return isinstance(value, list) and len(value) == length and all(is_count(v) for v in value)


def check_events(text):
    """({"lost": None or a range, "events": [entries as the page takes them]}, None) for the
    JSON of an "@events" line, or (None, why it is not acceptable)."""
    line, reason = check_object(text, EVENTS_KEYS)
    if line is None:
        return None, reason
    for key in ("ms", "runId"):
        if not is_count(line[key]):
            return None, f'"{key}" is not a count: {shown(line[key])}'
    if line["run"] not in RUNS:
        return None, f'"run" is not one of {", ".join(RUNS)}: {shown(line["run"])}'
    if not isinstance(line["more"], bool):
        return None, f'"more" is not true or false: {shown(line["more"])}'
    if not is_cursor(line["next"]):
        return None, f'"next" is not two counts: {shown(line["next"])}'
    lost = line["lost"]
    if lost is not None and not is_cursor(lost, 4):
        return None, f'"lost" is not four counts or null: {shown(lost)}'
    rows = line["e"]
    if not isinstance(rows, list):
        return None, f'"e" is not a list: {shown(rows)}'
    if len(rows) > EVENT_BATCH_MAX:
        return None, f'"e" has {len(rows)} entries, more than {EVENT_BATCH_MAX}'
    for index, row in enumerate(rows):
        if not is_cursor(row, 7):
            return None, f'"e" entry {index} is not seven counts: {shown(row)}'
    events = []
    for run_id, seq, tick, kind, code, a, b in rows:
        if kind == 1:
            code = "None" if code == STEP_NO_EVENT else named(STEP_EVENTS, code)
            a, b = named(STEP_MODES, a), named(STEP_MODES, b)
        elif kind == 3:
            code = named(FAIL_REASONS, code)
        elif kind == 4:
            code = named(RUNS, code)
        elif kind == 5:
            code = named(MESSAGE_TYPES, code)
        events.append({"at": {"runId": run_id, "seq": seq}, "tick": tick, "kind": named(EVENT_KINDS, kind),
                       "code": code, "a": a, "b": b})
    if lost is not None:
        lost = {"first": {"runId": lost[0], "seq": lost[1]}, "last": {"runId": lost[2], "seq": lost[3]}}
    return {"lost": lost, "events": events}, None


def parse_events(text):
    """The JSON of an "@events" line as {"lost": None or a range, "events": [entries as the
    page takes them]}, or None when it is not acceptable."""
    return check_events(text)[0]


def drop_report(what, bad, reason, text, length, unit="chars"):
    """The one line that reports a dropped line. `bad`: the count after this drop; `text`: the
    line or its start; `length`: of the whole line, in `unit`. The line's text is escaped, so
    nothing in it can act on a terminal or end the report early."""
    cut = f" (cut, {length} {unit})" if len(text) > REPORT_CHARS or length > len(text) else ""
    return f"bridge: dropped {what} (bad {bad}): {reason}: {ascii(text[:REPORT_CHARS])}{cut}"


def late_ms(history, now_ms, delay_ms):
    """How late a batch is against the smallest delay of the last LATE_BASE_WINDOW_MS, this
    batch included, or None when not above LATE_AFTER_MS. `history`: a deque of
    (arrival ms, delay ms) that this call adds to and prunes."""
    history.append((now_ms, delay_ms))
    while history[0][0] < now_ms - LATE_BASE_WINDOW_MS:
        history.popleft()
    late = delay_ms - min(delay for _, delay in history)
    return late if late > LATE_AFTER_MS else None


def make_sup(status, age_ms):
    return {"runId": status["runId"], "run": status["run"], "failReason": status["failReason"],
            "mode": status["mode"], "target": status["target"], "refused": status["refused"],
            "held": status["held"], "classifier": status["classifier"], "ageMs": age_ms}


def own_origin(origin, host):
    """True when a request with this Origin header may ask for a restart. `host`: the request's
    Host header or None. No Origin (not a browser's cross-site request): True. Otherwise the
    Origin must be http://<host>, and <host> must be 127.0.0.1 or localhost with a port. A page
    of another site has another Origin; a page of another local server has its own port in the
    Origin and this bridge's port in Host; a foreign name pointed at this machine is neither
    127.0.0.1 nor localhost."""
    if origin is None:
        return True
    if host is None or origin != "http://" + host:
        return False
    name, colon, port = host.rpartition(":")
    return colon == ":" and name in ("127.0.0.1", "localhost") and port.isascii() and port.isdigit()


def restart_verdict(sup, age_ms, launcher_open, asked, sent_ids):
    """Why no restart may be sent for run id `asked`, in words, or None when one may.
    `sup`: the newest status line or None; `age_ms`: its age; `launcher_open`: the launcher's
    output has not ended; `sent_ids`: run ids a restart was already sent for."""
    if not launcher_open:
        return "launcher output ended"
    if sup is None or age_ms > RESTART_STATUS_MAX_AGE_MS:
        return "no fresh supervisor status"
    if sup["runId"] != asked:
        return f"run {asked} is not the current run"
    if sup["run"] != "Failed":
        return f"run {asked} is not failed"
    if asked in sent_ids:
        return f"restart already sent for run {asked}"
    return None


def fault_verdict(sup, age_ms, launcher_open, asked, classifier, busy):
    """Why no fault request may be sent for run id `asked`, in words, or None when one may.
    `sup`, `age_ms`, `launcher_open` as in restart_verdict(); `classifier`: the number the
    request names, None for a request that names none; `busy`: a fault request is open."""
    if not launcher_open:
        return "launcher output ended"
    if sup is None or age_ms > RESTART_STATUS_MAX_AGE_MS:
        return "no fresh supervisor status"
    if sup["runId"] != asked:
        return f"run {asked} is not the current run"
    if sup["run"] != "Running":
        return f"run {asked} is not running"
    if classifier is not None:
        if sup["classifier"] == 0:
            return "no classifier"
        if sup["classifier"] != classifier:
            return f"classifier {classifier} is not the current classifier"
    if busy:
        return "another request is waiting for its answer"
    return None


def run_command(words, limit_s=RESTART_COMMAND_LIMIT_S):
    """Runs a control command: (exit status, first line of its stdout), or (None, "time
    limit") when it was killed at `limit_s`, or (None, "command not started"). The command
    gets none of the bridge's stdin (the launcher's lines). It runs in a process group of its
    own, and at the limit the whole group is killed: a child of the command (ssh) would
    otherwise keep the pipe open. Of the output only the first FAULT_OUTPUT_MAX bytes count."""
    try:
        proc = subprocess.Popen(words, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, start_new_session=True)
    except (OSError, ValueError):
        return None, "command not started"
    try:
        out = proc.communicate(timeout=limit_s)[0]
    except subprocess.TimeoutExpired:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except OSError:
            pass
        try:
            proc.communicate(timeout=1.0)
        except subprocess.TimeoutExpired:    # something outside the group holds the pipe: not waited for
            proc.stdout.close()
        return None, "time limit"
    text = out[:FAULT_OUTPUT_MAX].decode("ascii", "replace")
    return proc.returncode, text.split("\n", 1)[0].rstrip("\r")


def printable(char):
    return " " <= char <= "~"


def launcher_answer(status, line):
    """What a control command's end says: ("accepted", ""), ("rejected", the launcher's
    reason as received) or ("no answer", why). `status`, `line`: as run_command() gives them;
    faultctl's lines are in faultctl/main.cpp."""
    if status is None:
        return "no answer", line
    if status == 0 and line == "accepted":
        return "accepted", ""
    if status == 1 and line.startswith("rejected: "):
        text = line[len("rejected: "):]
        if 1 <= len(text) <= FAULT_REASON_MAX and all(printable(char) for char in text):
            return "rejected", text
    said = "".join(char if printable(char) else "?" for char in line[:FAULT_REASON_MAX])
    return "no answer", said or f"exit status {status}, no output"


def item_span(item):
    """First and last cursor an item of the event store stands for."""
    if "lost" in item:
        return item["lost"]["first"], item["lost"]["last"]
    return item["e"]["at"], item["e"]["at"]


def events_message(batches):
    return b"".join(b"event: events\ndata: " + json.dumps(batch, separators=(",", ":")).encode() + b"\n\n"
                    for batch in batches)


def make_frame(line, source, bad, sup=None):
    return {
        "v": 1, "connected": True, "replay": False, "source": source,
        "sim": {"seq": line["seq"], "runId": line["runId"], "run": RUN_NAMES[line["run"]],
                "joints": line["joints"], "targets": line["targets"], "force": line["force"],
                "limit": line["limit"], "driven": line["driven"], "object": line["object"]},
        "sup": sup, "skipped": line["skipped"], "bad": bad,
    }


class Recorder:
    """The recording file of --record. Not thread safe by itself: Feed calls it with `changed`
    held, so the lines are in the order the feed changed."""

    def __init__(self, path, source, clock=time.monotonic, wall=None):
        """Raises FileExistsError for a file that exists, OSError when it cannot be written."""
        self.path = path
        self.file = open(path, "x", encoding="utf-8")
        self.start = clock()
        wall = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()) if wall is None else wall
        self._line({"rec": 1, "kind": "start", "wall": wall, "source": source})

    def _line(self, record):
        self.file.write(json.dumps(record, separators=(",", ":")) + "\n")
        self.file.flush()

    def write(self, now, kind, fields):
        """One line at bridge time `now`. None, or the report of the error that ended the
        recording. After an error or close() nothing more is written."""
        if self.file is None:
            return None
        try:
            self._line({"t": max(0, round((now - self.start) * 1000)), "kind": kind, **fields})
        except (OSError, ValueError) as error:
            self.close()
            return f"bridge: recording to {self.path} ended, the file is incomplete: {error}"
        return None

    def close(self):
        file, self.file = self.file, None
        if file is not None:
            try:
                file.close()
            except OSError:
                pass


def check_record(text):
    """((t, kind, value), None) for a line of a recording after the first, or (None, why it is
    not one). value: a frame as the bytes a replay sends (with "replay":true), an events
    message, a mark's text, None for the end line."""
    try:
        record = json.loads(text)
    except (ValueError, RecursionError):
        return None, "not JSON"
    if not isinstance(record, dict):
        return None, "not a JSON object"
    t, kind = record.get("t"), record.get("kind")
    if not is_count(t):
        return None, '"t" is not a count'
    if kind == "frame":
        frame = record.get("frame")
        if not (isinstance(frame, dict) and set(frame) == set(FRAME_KEYS) and frame["v"] == 1
                and frame["connected"] is True and isinstance(frame["sim"], dict)
                and (frame["sup"] is None or isinstance(frame["sup"], dict))):
            return None, '"frame" is not a v1 frame'
        return (t, kind, json.dumps({**frame, "replay": True}, separators=(",", ":")).encode()), None
    if kind == "events":
        message = record.get("message")
        if not (isinstance(message, dict) and set(message) <= {"events", "lost", "lateMs"}
                and isinstance(message.get("events"), list)
                and all(isinstance(entry, dict) for entry in message["events"])
                and isinstance(message.get("lost", {}), dict) and is_count(message.get("lateMs", 0))):
            return None, '"message" is not an events message'
        return (t, kind, message), None
    if kind == "mark":
        if record.get("what") not in MARKS:
            return None, f'"what" is not one of {", ".join(MARKS)}'
        return (t, kind, record["what"]), None
    if kind == "end":
        return (t, kind, None), None
    return None, '"kind" is not one of frame, events, mark, end'


def load_recording(path):
    """(records for play(), reports of skipped lines, count of skipped lines, None), or
    (None, None, 0, why the file is not a recording). An end record that is not the last
    valid record is skipped and counted."""
    try:
        with open(path, encoding="utf-8", errors="replace") as file:
            lines = file.read().split("\n")
    except OSError as error:
        return None, None, 0, f"cannot read {path}: {error}"
    if lines and lines[-1] == "":
        lines.pop()
    try:
        first = json.loads(lines[0]) if lines else None
    except (ValueError, RecursionError):
        first = None
    if not (isinstance(first, dict) and first.get("rec") == 1 and first.get("kind") == "start"
            and not isinstance(first["rec"], bool)):
        return None, None, 0, f'{path} is not a recording: the first line is not {{"rec":1,"kind":"start",...}}'
    records, reports, skipped = [], [], 0
    for number, text in enumerate(lines[1:], 2):
        record, reason = check_record(text)
        if record is not None and records and records[-1][1] == "end":
            records.pop()       # an end line that was not the last valid record
            skipped += 1
            if skipped <= REPORT_LIMIT:
                reports.append(f"bridge: recording line {end_line} skipped: an end line before the last line")
        if record is not None:
            records.append(record)
            end_line = number
            continue
        skipped += 1
        if skipped <= REPORT_LIMIT:
            reports.append(f"bridge: recording line {number} skipped: {reason}")
    if skipped > REPORT_LIMIT:
        reports.append(f"bridge: {skipped} recording lines skipped; the first {REPORT_LIMIT} are reported above")
    return records, reports, skipped, None


def recording_end(records):
    """"ended" when the last record is the end line, else "incomplete"."""
    return "ended" if records and records[-1][1] == "end" else "incomplete"


def play(feed, records, clock=time.monotonic, sleep=time.sleep):
    """Gives `records` to `feed` once, each at its recorded time after this call."""
    start = clock()
    for t, kind, value in records:
        delay = start + t / 1000.0 - clock()
        if delay > 0:
            sleep(delay)
        feed.replayed(kind, value)


def replay_loop(feed, records, skipped=0):
    feed.rec_skipped = skipped
    feed.has_client.wait()
    play(feed, records)
    feed.replay_closed(recording_end(records))


class Client:
    """What one page client has been sent so far."""

    def __init__(self, version, drops, pos):
        self.version = version
        self.drops = drops
        self.next_ok = 0.0
        self.pos = pos          # items of the event store sent or missed so far
        self.closing_sent = False   # replay: the closing state has been sent
        self.missed = None      # [first cursor, last cursor] of items dropped before it got them


class Feed:
    """The newest accepted lines, the event store and the counters, shared by the telemetry
    reader, the launcher-line reader and the page clients. Everything is guarded by `changed`."""

    def __init__(self, source, restart_command=None, report_to=None, recorder=None, replay=False,
                 fault_command=None):
        self.changed = threading.Condition()
        self.report_to = sys.stderr if report_to is None else report_to   # reports of dropped lines
        self.report_lock = threading.Lock()   # one report is one whole write
        self.source = source
        self.restart_command = restart_command   # words of the command, or None: no control route
        self.launcher_open = False   # the launcher's output is being read and has not ended
        self.restarted = set()       # run ids a restart was sent for, or is being sent for
        self.fault_command = fault_command       # words of the command, or None: no control route
        self.fault_open = False      # a fault request's command is running
        self.connected = False
        self.drops = 0          # telemetry connections that ended
        self.line = None
        self.version = 0        # accepted telemetry and status lines so far
        self.fresh = False      # the current telemetry connection has given a line
        self.last_seq = None
        self.bad = 0
        self.status = None      # newest "@status" line
        self.status_at = 0.0    # its arrival, bridge clock, seconds
        self.tick_ms = None
        self.store = collections.deque()   # {"lost": range} or {"e": entry, "lateMs": N or None}
        self.total = 0          # items ever stored; the oldest held has index total - len(store)
        self.delays = collections.deque()
        self.clients = set()
        self.recorder = recorder     # a Recorder, or None: not recording (or recording ended)
        self.replay = replay         # fed by play() from a recording; no action is accepted
        self.replay_frame = None     # replay: the newest recorded frame, as bytes
        self.rec_skipped = 0         # replay: lines of the file load_recording skipped
        self.closing = None          # replay: the closing state, as bytes, once the last record was given
        self.has_client = threading.Event()   # a page client has connected at least once

    def _record(self, now, kind, **fields):
        """One line of the recording, if there is one. Gives the report when writing failed;
        that ends the recording. Called with `changed` held."""
        if self.recorder is None:
            return None
        report = self.recorder.write(now, kind, fields)
        if report is not None:
            self.recorder = None
        return report

    def _record_frame(self, now):
        """Records the frame of this moment when a page client would be owed one."""
        if self.recorder is None or not (self.connected and self.fresh):
            return None
        return self._record(now, "frame", frame=make_frame(self.line, self.source, self.bad, self._sup(now)))

    def opened(self, clock=time.monotonic):
        """A telemetry connection opened (or replaced the one before)."""
        with self.changed:
            self.connected = True
            self.last_seq = None    # seq rises within one connection; a new hand-sim starts again
            self.fresh = False
            report = self._record(clock(), "mark", what="telemetry connected")
            self.changed.notify_all()
        self._say(report)

    def closed(self, clock=time.monotonic):
        with self.changed:
            self.connected = False
            self.drops += 1
            report = self._record(clock(), "mark", what="telemetry ended")
            self.changed.notify_all()
        self._say(report)

    def stop(self, clock=time.monotonic):
        """The bridge is stopping in order: the recording gets its end line."""
        with self.changed:
            report = self._record(clock(), "end")
            if self.recorder is not None:
                self.recorder.close()
                self.recorder = None
        self._say(report)

    def replayed(self, kind, value):
        """One record of a recording (check_record), now. Nothing is recorded or measured."""
        with self.changed:
            if kind == "frame":
                self.replay_frame = value
                self.connected = self.fresh = True
                self.version += 1
            elif kind == "events":
                self._keep(value.get("lost"), value["events"], value.get("lateMs"))
            elif value == "telemetry connected":
                self.connected, self.fresh = True, False
            elif value == "telemetry ended" and self.connected:
                self.connected = False
                self.drops += 1
            self.changed.notify_all()

    def replay_closed(self, ending):
        """The last record has been given: from now on every client gets the closing state once."""
        with self.changed:
            frame = {"v": 1, "connected": False, "replay": True, "recording": ending,
                     "recSkipped": self.rec_skipped}
            self.closing = b"data: " + json.dumps(frame, separators=(",", ":")).encode() + b"\n\n"
            self.changed.notify_all()

    def _replay_bytes(self, data):
        """`data` (an SSE message of a replay) with recSkipped added while that is above 0."""
        if not self.rec_skipped:
            return data
        frame = json.loads(data[len(b"data: "):])
        frame["recSkipped"] = self.rec_skipped
        return b"data: " + json.dumps(frame, separators=(",", ":")).encode() + b"\n\n"

    def _drop(self, what, reason, text, length, unit="chars"):
        """Counts one dropped line. Gives what to write about it, or None: a report for each of
        the first REPORT_LIMIT, one closing line for the next, then nothing. Called with
        `changed` held."""
        self.bad += 1
        if self.bad <= REPORT_LIMIT:
            return drop_report(what, self.bad, reason, text, length, unit)
        if self.bad == REPORT_LIMIT + 1:
            return (f"bridge: more lines dropped (bad {self.bad}); the first {REPORT_LIMIT} are reported above, "
                    f"further drops are only counted")
        return None

    def _say(self, report):
        """Writes a report as one line in one write. Called without `changed`, so a terminal
        that does not take it holds up no page client. A stream that cannot be written to
        stops no reader."""
        if report is None:
            return
        with self.report_lock:
            try:
                self.report_to.write(report + "\n")
                self.report_to.flush()
            except (OSError, ValueError):
                pass

    def reject(self, length, start):
        """An unfinished telemetry line of `length` bytes, beginning with the text `start`, was
        thrown away."""
        with self.changed:
            report = self._drop("unfinished telemetry line",
                                f"{length} bytes without a line end, limit {LINE_LIMIT}", start, length, "bytes")
        self._say(report)

    def take(self, text, clock=time.monotonic):
        """One complete line. True when it was accepted."""
        now = clock()
        with self.changed:
            if len(text) > LINE_LIMIT:
                line, reason = None, f"{len(text)} chars in a complete line, limit {LINE_LIMIT}"
            else:
                line, reason = check_line(text, self.last_seq)
            if line is not None:
                self.last_seq = line["seq"]
                self.line = line
                self.fresh = True
                self.version += 1
                report = self._record_frame(now)
                self.changed.notify_all()
            else:
                report = self._drop("telemetry line", reason, text, len(text))
        self._say(report)
        return line is not None

    def take_launcher(self, text, clock=time.monotonic):
        """One complete line of the launcher that starts with "@". True when it was accepted."""
        now = clock()
        with self.changed:
            taken = False
            if text.startswith("@status "):
                status, reason = check_status(text[8:])
                reason = f"@status: {reason}"
                if status is not None:
                    self.status, self.status_at = status, now
                    self.tick_ms = status["tickMs"]
                    self.source = status["source"]
                    self.version += 1
                    report = self._record_frame(now)
                    taken = True
            elif text.startswith("@events "):
                batch, reason = check_events(text[8:])
                reason = f"@events: {reason}"
                if batch is not None:
                    message = self._store(batch, now * 1000.0)
                    report = None if message is None else self._record(now, "events", message=message)
                    taken = True
            else:
                reason = 'starts with neither "@status " nor "@events "'
            if taken:
                self.changed.notify_all()
            else:
                report = self._drop("launcher line", reason, text, len(text))
        self._say(report)
        return taken

    def _store(self, batch, now_ms):
        """Stores a batch with its lateness measured now. Gives the batch as one events
        message, or None when it held nothing."""
        late = None
        if batch["events"] and self.tick_ms is not None:
            late = late_ms(self.delays, now_ms, now_ms - batch["events"][0]["tick"] * self.tick_ms)
            late = None if late is None else round(late)
        if batch["lost"] is None and not batch["events"]:
            return None
        self._keep(batch["lost"], batch["events"], late)
        message = {"events": batch["events"]}
        if batch["lost"] is not None:
            message["lost"] = batch["lost"]
        if late is not None:
            message["lateMs"] = late
        return message

    def _keep(self, lost, events, late):
        items = [{"lost": lost}] if lost is not None else []
        items += [{"e": entry, "lateMs": late} for entry in events]
        for item in items:
            if len(self.store) == EVENT_STORE:
                index = self.total - len(self.store)
                first, last = item_span(self.store.popleft())
                for client in self.clients:     # whoever had not got it has now missed it
                    if client.pos <= index:
                        client.missed = [first, last] if client.missed is None else [client.missed[0], last]
                        client.pos = index + 1
            self.store.append(item)
            self.total += 1

    def launcher(self, is_open, clock=time.monotonic):
        with self.changed:
            ended = self.launcher_open and not is_open
            self.launcher_open = is_open
            report = self._record(clock(), "mark", what="launcher output ended") if ended else None
        self._say(report)

    def restart(self, asked, run=run_command, clock=time.monotonic):
        """The page's restart for run id `asked`: (HTTP status, reason). Runs the command at
        most once per run id that it succeeded for. 200: the launcher rejected the request and
        the reason is the launcher's."""
        with self.changed:
            if self.replay:
                return 409, "telemetry replay"
            if self.restart_command is None:
                return 409, "no control route"
            age_ms = (clock() - self.status_at) * 1000
            reason = restart_verdict(self.status, age_ms, self.launcher_open, asked, self.restarted)
            if reason is not None:
                return 409, reason
            self.restarted.add(asked)    # before the command runs: a second request cannot pass
        result, reason = launcher_answer(*run(self.restart_command + [str(int(asked))]))
        if result == "accepted":
            return 202, ""
        with self.changed:
            self.restarted.discard(asked)
        if result == "rejected":
            return 200, reason
        return 502, "restart command failed"

    def fault(self, action, asked, classifier=None, run=None, clock=time.monotonic):
        """One fault request of the page: (HTTP status, result, reason). `action`: a word of
        FAULT_ROUTES; `classifier`: the number the request names, or None. The command runs
        inside this call or not at all, and one at a time for the whole bridge."""
        with self.changed:
            if self.replay:
                return 409, "refused", "telemetry replay"
            if self.fault_command is None:
                return 409, "refused", "no control route"
            age_ms = (clock() - self.status_at) * 1000
            reason = fault_verdict(self.status, age_ms, self.launcher_open, asked, classifier, self.fault_open)
            if reason is not None:
                return 409, "refused", reason
            self.fault_open = True
        words = self.fault_command + [action, str(int(asked))]
        if classifier is not None:
            words.append(str(int(classifier)))
        try:
            if run is None:
                answer = run_command(words, FAULT_COMMAND_LIMIT_S)
            else:
                answer = run(words)
        finally:
            with self.changed:
                self.fault_open = False
        result, reason = launcher_answer(*answer)
        return FAULT_CODES[result], result, reason

    def _sup(self, now):
        return None if self.status is None else make_sup(self.status, max(0, round((now - self.status_at) * 1000)))

    def frame(self, clock=time.monotonic):
        with self.changed:
            return None if self.line is None else make_frame(self.line, self.source, self.bad, self._sup(clock()))

    def client(self):
        """A new page client. It is owed everything the event store holds."""
        with self.changed:
            client = Client(self.version, self.drops if self.connected else self.drops - 1,
                            self.total - len(self.store))
            self.clients.add(client)
            self.has_client.set()
            return client

    def gone(self, client):
        with self.changed:
            self.clients.discard(client)

    def _events_for(self, client):
        """The batches `client` is owed now, at most EVENTS_PER_WAIT items; moves its position."""
        batches = []
        if client.missed is not None:
            batches.append({"lost": {"first": client.missed[0], "last": client.missed[1]}, "events": []})
            client.missed = None
        offset = client.pos - (self.total - len(self.store))
        count = min(len(self.store) - offset, EVENTS_PER_WAIT)
        for i in range(offset, offset + count):
            item = self.store[i]
            if "lost" in item:
                batches.append({"lost": item["lost"], "events": []})
                continue
            late = item["lateMs"]
            if not batches or batches[-1].get("lateMs") != late:
                batches.append({"events": []} if late is None else {"lateMs": late, "events": []})
            batches[-1]["events"].append(item["e"])
        client.pos += count
        return batches

    def wait(self, client, clock=time.monotonic):
        """Blocks until `client` is owed something and returns the bytes for its stream."""
        with self.changed:
            idle_at = clock() + IDLE_S
            while True:
                now = clock()
                if client.drops != self.drops:
                    client.drops = self.drops
                    return self._replay_bytes(DOWN_REPLAY) if self.replay else DOWN
                if client.missed is not None or client.pos < self.total:
                    return events_message(self._events_for(client))
                until = idle_at
                if self.connected and self.fresh and self.version > client.version:
                    if now >= client.next_ok:
                        client.version = self.version
                        client.next_ok = now + FRAME_MIN_S
                        if self.replay:
                            return self._replay_bytes(b"data: " + self.replay_frame + b"\n\n")
                        frame = make_frame(self.line, self.source, self.bad, self._sup(now))
                        return b"data: " + json.dumps(frame, separators=(",", ":")).encode() + b"\n\n"
                    until = min(until, client.next_ok)
                if self.closing is not None and not client.closing_sent:
                    client.closing_sent = True
                    return self.closing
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
            feed.reject(len(pending), pending[:REPORT_CHARS].decode("utf-8", "replace"))
            pending = b""


def launcher_loop(stream, feed, other):
    """Reads the launcher's stdout to its end. Never writes to it. Lines that do not start
    with "@" go to `other` as they are."""
    feed.launcher(True)
    try:
        for raw in iter(lambda: stream.readline(LAUNCHER_LINE_LIMIT), b""):
            if raw.startswith(b"@"):
                feed.take_launcher(raw.decode("utf-8", "replace").rstrip("\r\n"))
            else:
                other.write(raw)
                other.flush()
    finally:
        feed.launcher(False)


def make_handler(feed):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path in ("/", "/dashboard.html"):
                self.page()
            elif path == "/stream":
                self.stream()
            elif path.startswith("/fonts/") and path[len("/fonts/"):] in FONTS:
                self.font(FONTS[path[len("/fonts/"):]])
            else:
                self.send_error(404)

        def do_POST(self):
            self.close_connection = True    # whatever was sent as a body is not read further
            fault = FAULT_ROUTES.get(self.path)     # the path is only ever compared
            if self.path != "/restart" and fault is None:
                self.send_error(404)
                return
            refused = "refused" if fault is not None else None
            if not own_origin(self.headers.get("Origin"), self.headers.get("Host")):
                self.answer(403, "foreign origin", refused)
                return
            if feed.replay:     # no action in replay, whatever the body
                self.answer(409, "telemetry replay", refused)
                return
            keys = ("runId",) if fault is None else fault[1]
            asked = None
            try:
                length = int(self.headers.get("Content-Length", ""))
                if 0 < length <= RESTART_BODY_MAX:
                    body = json.loads(self.rfile.read(length))
                    if isinstance(body, dict) and set(body) == set(keys) and all(is_count(body[key]) for key in keys):
                        asked = body
            except (ValueError, OSError):
                pass
            if asked is None:
                self.answer(400, "body is not {" + ",".join(f'"{key}":N' for key in keys) + "}", refused)
            elif fault is None:
                code, reason = feed.restart(asked["runId"])
                self.answer(code, reason, "rejected" if code == 200 else None)
            else:
                code, result, reason = feed.fault(fault[0], asked["runId"], asked.get("classifier"))
                self.answer(code, reason, result)

        def answer(self, code, reason, result=None):
            """`result`: None for the answers of /restart that carry none; then "sent" is true
            for 202 alone. Otherwise "sent" is true unless the bridge itself refused."""
            if result is None:
                fields = {"sent": code == 202, "reason": reason}
            else:
                fields = {"sent": result != "refused", "result": result, "reason": reason}
            body = json.dumps(fields, separators=(",", ":")).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)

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

        def font(self, file):
            try:
                body = file.read_bytes()
            except OSError:
                self.send_error(500)
                return
            self.send_response(200)
            self.send_header("Content-Type", "font/woff2")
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
            finally:
                feed.gone(client)

        def log_message(self, *args):
            pass

    return Handler


class HttpServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main(argv=None):
    parser = argparse.ArgumentParser(description="hand-sim telemetry and launcher status lines to the dashboard page")
    parser.add_argument("--telemetry-port", type=int, default=9200)
    parser.add_argument("--http-port", type=int, default=8600)
    parser.add_argument("--source", choices=SOURCES, default="RecordedEmg",
                        help="what feeds the pipeline in the guest; shown in the page's source bar")
    parser.add_argument("--launcher-lines", choices=("-",), default=None,
                        help="'-': read the stdout of `launcher -s` from stdin")
    parser.add_argument("--restart-command", default=None, metavar="COMMAND",
                        help="program and arguments run, without a shell, for an accepted POST /restart")
    parser.add_argument("--fault-command", default=None, metavar="COMMAND",
                        help="program and arguments run, without a shell, for an accepted POST /fault/<name>")
    parser.add_argument("--record", default=None, metavar="FILE",
                        help="write every frame and events batch to FILE, which must not exist")
    parser.add_argument("--replay", default=None, metavar="FILE",
                        help="serve a recording as TELEMETRY REPLAY instead of a live run")
    args = parser.parse_args(argv)
    if args.replay is not None:
        for name in ("record", "launcher_lines", "restart_command", "fault_command"):
            if getattr(args, name) is not None:
                print(f"bridge: --replay takes no --{name.replace('_', '-')}: a replay records nothing, "
                      f"reads no launcher and accepts no action", file=sys.stderr)
                return 2
        return serve_replay(args)
    commands = {}
    for name in ("restart", "fault"):
        text = getattr(args, name + "_command")
        commands[name] = None
        if text is not None:
            try:
                commands[name] = shlex.split(text)
            except ValueError:
                commands[name] = []
            if not commands[name]:
                print(f"bridge: --{name}-command wants a program and its arguments", file=sys.stderr)
                return 2

    telemetry = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    telemetry.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    recorder = None
    if args.record is not None:
        try:
            recorder = Recorder(args.record, args.source)
        except FileExistsError:
            print(f"bridge: {args.record} exists; a recording is never overwritten or appended to", file=sys.stderr)
            return 2
        except OSError as error:
            print(f"bridge: cannot record to {args.record}: {error}", file=sys.stderr)
            return 2
    try:
        telemetry.bind(("127.0.0.1", args.telemetry_port))
        telemetry.listen(4)
        feed = Feed(args.source, commands["restart"], recorder=recorder, fault_command=commands["fault"])
        http = HttpServer(("127.0.0.1", args.http_port), make_handler(feed))
    except OSError as error:
        print(f"bridge: cannot listen: {error}", file=sys.stderr)
        return 1

    print(f"telemetry 127.0.0.1:{telemetry.getsockname()[1]}")
    print(f"page http://127.0.0.1:{http.server_address[1]}/?live=1", flush=True)
    threading.Thread(target=telemetry_loop, args=(telemetry, feed), daemon=True).start()
    if args.launcher_lines == "-":
        threading.Thread(target=launcher_loop, args=(sys.stdin.buffer, feed, sys.stderr.buffer),
                         daemon=True).start()
    return serve(http, feed)


class Stopped(Exception):
    """SIGTERM arrived."""


def serve(http, feed):
    """Serves until Ctrl-C (status 0) or SIGTERM (status 143, as a process the signal ended
    would give a shell), then lets the feed end its recording."""
    def stopped(*_):
        raise Stopped
    try:
        signal.signal(signal.SIGTERM, stopped)
    except ValueError:
        pass    # not the main thread: SIGTERM ends the process as before
    status = 0
    try:
        http.serve_forever()
    except KeyboardInterrupt:
        pass
    except Stopped:
        status = 143
    feed.stop()
    return status


def serve_replay(args):
    records, reports, skipped, error = load_recording(args.replay)
    if error is not None:
        print(f"bridge: {error}", file=sys.stderr)
        return 2
    for report in reports:
        print(report, file=sys.stderr)
    feed = Feed(args.source, replay=True)
    try:
        http = HttpServer(("127.0.0.1", args.http_port), make_handler(feed))
    except OSError as error:
        print(f"bridge: cannot listen: {error}", file=sys.stderr)
        return 1
    print(f"replay {args.replay}")
    print(f"page http://127.0.0.1:{http.server_address[1]}/?live=1", flush=True)
    threading.Thread(target=replay_loop, args=(feed, records, skipped), daemon=True).start()
    return serve(http, feed)


if __name__ == "__main__":
    STATUS = main()
    # Not sys.exit: a reader thread may sit in a read of stdin, and the interpreter's own
    # shutdown aborts on that. The recording is closed by now.
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(STATUS)
