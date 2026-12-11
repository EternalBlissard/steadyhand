#!/usr/bin/env python3
"""Layout and status check for host/dashboard.html.

Runs headless Chromium at 1920x1080 on the page with ?probe=1, reads the probe JSON from the
dumped DOM, writes a screenshot to build/dashboard/frame.png and tests the layout rules. Then
runs the page once per row of the status table (scripted session inside the page, switches
?frame, ?age, ?pressed, ?replay), compares the probe with the row and writes
build/dashboard/state-<row>.png. Rows with event keys also check the event list and the pinned
incident sentence (scripted event batches inside the page, EVENT_SCRIPT). Every row checks the
header, the fixed chips, the source mode, the gesture chips, the replay watermark and the
mode-change cue; one more run with reduced motion checks that the cue has no transition.
Fault toolbar (DD-8): every row checks the six cells (label, key, state line, the reason a
button may not be pressed); the rows of FAULT_ROWS (switches ?fault, ?answer, ?focus) check a
request and its answers, the keys that must do nothing and the reason shown on focus, each with
build/dashboard/state-<row>.png. The badge has its fill only while the run is Running.
The live row starts host/bridge.py on free ports, plays hand-sim's part on the telemetry port
and reads the page (?live=1) through Chromium's DevTools port while the frames arrive: before
any telemetry, rest pose, closed pose in a running trial, a failed run, sender closed. Then it
plays the launcher's part on the bridge's stdin (status and event lines of launcher -s): mode,
fail reason and event list from the supervisor's data, a lost range, a late batch, the restart
button, the fault keys against a script that plays the bridge's --fault-command (acknowledged,
rejected, no answer), and the status going stale while telemetry stays fresh.
Fonts: every run waits until the page's font faces have ended loading (a virtual-time budget
for the file:// runs, a wait on the probe for the live row), then checks that each face of
FONT_FACES is loaded and that both families are drawn from the files in host/fonts/ (a text
sample measures differently than in the fallback list alone).
Accessibility (DD-10), on every row: the contrast of every text against what lies behind it
(WCAG 2.x relative luminance, from the colours Chromium reports; opacity composed first, a hatch
taken at its lighter stripe), the waiting outline, the tab stops with their focus ring, the one
polite live region and the elements that have a transition. One run with ?hairline shows the
contrast check failing. Runs with ?steps=1 read the sentences a session announces; two runs with
reduced motion look for any duration above 0; three runs at 1279 px check the stacked layout
(build/dashboard/narrow-<name>.png, as tall as the page) and one at 1280 px that nothing moved.
Prints one line per check and ends with "dashboard  PASS" or "dashboard  FAIL".

Chromium: the CHROME environment variable, else the newest build in the Playwright cache.
Not a pytest file on purpose: it needs a browser, so it is not part of the host tests.
"""
import base64
import contextlib
import glob
import html
import json
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAGE = ROOT / "host" / "dashboard.html"
OUT_DIR = ROOT / "build" / "dashboard"
SHOT = OUT_DIR / "frame.png"
W, H = 1920, 1080
REGIONS = ["region-source", "region-hand", "region-incident", "region-diagnostics", "region-faults"]
EPS = 0.01
# The page's @font-face rules: (family, weight), one file in host/fonts/ each.
FONT_FACES = [("IBM Plex Sans", "400"), ("IBM Plex Sans", "500"), ("IBM Plex Sans", "600"),
              ("IBM Plex Sans", "700"), ("IBM Plex Mono", "400"), ("IBM Plex Mono", "600")]
# Virtual time a --dump-dom or --screenshot run is given after load. Chromium holds virtual
# time while a font file is being read, so the probe and the picture come after the fonts;
# shorter than one tick of the page (250 ms), so no script step passes in it.
FONT_WAIT_MS = 100


def find_chrome():
    env = os.environ.get("CHROME")
    if env:
        return env if os.access(env, os.X_OK) else None
    cache = Path.home() / ".cache" / "ms-playwright"
    found = []
    for pattern in ("chromium-*/chrome-linux*/chrome",
                    "chromium_headless_shell-*/chrome-headless-shell-linux*/chrome-headless-shell"):
        for path in glob.glob(str(cache / pattern)):
            m = re.search(r"-(\d+)/", path)
            if m and os.access(path, os.X_OK):
                found.append((int(m.group(1)), path))
    return max(found)[1] if found else None


def run_chrome(chrome, profile, *args, size=(W, H)):
    cmd = [chrome, "--headless", "--no-sandbox", "--disable-gpu", "--no-first-run",
           f"--user-data-dir={profile}", f"--window-size={size[0]},{size[1]}",
           "--force-device-scale-factor=1", f"--virtual-time-budget={FONT_WAIT_MS}", *args]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=120)


def png_size(path):
    with open(path, "rb") as f:
        head = f.read(24)
    if len(head) < 24 or head[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    return struct.unpack(">II", head[16:24])


def overlap(a, b):
    return (min(a["x"] + a["w"], b["x"] + b["w"]) - max(a["x"], b["x"]) > EPS and
            min(a["y"] + a["h"], b["y"] + b["h"]) - max(a["y"], b["y"]) > EPS)


def font_problems(p):
    """What is wrong with the fonts of a probe, as a list of short texts."""
    fonts = p.get("fonts")
    if not fonts or not fonts.get("settled"):
        return ["fonts: the probe was written before the fonts ended loading"]
    bad = []
    got = sorted((f["family"], f["weight"]) for f in fonts["faces"])
    if got != sorted(FONT_FACES):
        bad.append(f"fonts: faces {got}, expected {sorted(FONT_FACES)}")
    bad += [f'font {f["family"]} {f["weight"]}: {f["status"]}' for f in fonts["faces"] if f["status"] != "loaded"]
    for family in sorted({family for family, _ in FONT_FACES}):
        m = fonts["drawn"].get(family)
        if m is None:
            bad.append(f"font {family}: not the first name of a font token")
        elif m["width"] <= 0 or abs(m["width"] - m["fallbackWidth"]) < 1:
            bad.append(f'font {family}: not drawn (sample {m["width"]:g} px, fallback {m["fallbackWidth"]:g} px)')
    return bad


def read_probe(dom):
    m = re.search(r'<pre id="probe"[^>]*>(.*?)</pre>', dom.stdout, re.S)
    if not m or not m.group(1).strip():
        return None
    return json.loads(html.unescape(m.group(1)))


# Status table rows. Script indices are those of SCRIPT in the page: 0 waiting, 1 running
# (ACTIVE, run 7), 2-4 no frame, 8 failed live (ForceStale, HOLD_SAFE), 9 disconnected after
# the failure, 11 waiting for the echo of run 8, 12 running run 8.
# Event batches (EVENT_SCRIPT): 1 run 7 starts, 5 a lost range 4-9 and a refused command, 7 a
# late batch (seq 10-11) and the command deadline, 8 the run fails, 12 run 8 starts.
REASON = "force reading too old"
LOST = "events 4–9 lost · sequence incomplete"
DENIED = "DENIED · sender not authorised · state unchanged"
LATE = " · arrived 0.8 s late"
PENDING = "WAITING: reset not yet confirmed"
HEADER = "steadyhand · prosthetic-hand safety supervisor on QNX · SIMULATION"
FIXED_CHIPS = ["model calibrated to one wearer", "live run: not checked against the formal model"]
GESTURES = ["rest", "hand open", "hand close", "pinch", "point", "wrist extension"]   # ml/train.py order
CAPTION = "wrist extension: recognised, wrist not modelled"
FIXTURE = "LIVE · fixture input"
RECORDED = "LIVE · recorded EMG input"
REPLAY = "TELEMETRY REPLAY"
REDUCED_MOTION = "frame=7&age=0.5"   # a row with the cue on, run again with reduced motion
# Row keys added by the header and chips task: lit (index of the lit gesture chip, None: none
# lit; script: 0 rest, 1 hand close, 5 wrist extension, 7 hand close, 8-11 rest, 12 hand open),
# replay (watermark, no fault buttons), cue (mode-cue class; mode changes arrive at 1, 7, 11, 12).
# why: the reason the four built fault buttons may not be pressed (none: they may).
WAITING_WHY, FAILED_WHY, STALE_WHY, CLOSED_WHY = "run waiting", "run failed", "source stale", "disconnected"
PENDING_WHY = "restart not yet confirmed"
ROWS = [
    ("1", "running live", "frame=1", dict(
        source=FIXTURE, lit=2, cue=True, badge="ACTIVE", run="RUNNING", dim=False, hatch=False, panel=False)),
    ("2", "waiting live", "frame=0", dict(
        source=FIXTURE, lit=0, cue=False, badge="RELAX_SAFE", run="WAITING", dim=False, hatch=False, panel=False,
        why=WAITING_WHY)),
    ("3", "stale", "frame=1&age=3", dict(
        source="STALE · 3 s", lit=None, cue=False, last="Last confirmed: ACTIVE, 3 s ago", run="RUNNING",
        dim=True, hatch=True, panel=False, small=True, why=STALE_WHY)),
    ("4", "disconnected", "frame=6", dict(
        source="DISCONNECTED", lit=None, last="Last confirmed: ACTIVE, 1 s ago", run="RUNNING",
        dim=True, hatch=False, panel=False, outline=True, why=CLOSED_WHY)),
    ("5", "failed live", "frame=8", dict(
        source=FIXTURE, lit=0, badge="HOLD_SAFE", run="FAILED: " + REASON, dim=False, hatch=False,
        panel=True, reason=REASON, restart_disabled=False, small=True,
        incident="Run failed: " + REASON, lost=LOST, why=FAILED_WHY)),
    ("6a", "failed stale", "frame=8&age=3", dict(
        source="STALE · 3 s", lit=None, last="Last confirmed: HOLD_SAFE, 3 s ago", run="FAILED: " + REASON,
        dim=True, hatch=True, panel=True, reason=REASON, restart_disabled=True, why=STALE_WHY)),
    ("6b", "failed disconnected", "frame=9", dict(
        source="DISCONNECTED", lit=None, last="Last confirmed: HOLD_SAFE, 1 s ago", run="FAILED: " + REASON,
        dim=True, hatch=False, panel=True, reason=REASON, restart_disabled=True, why=CLOSED_WHY)),
    ("6c", "failed replay", "frame=8&replay=1", dict(
        source=REPLAY, replay=True, lit=0, small=True, badge="HOLD_SAFE", run="FAILED: " + REASON, dim=False, hatch=False,
        panel=True, reason=REASON, restart_disabled=True)),
    ("7", "restart pressed", "frame=8&pressed=1", dict(
        source=FIXTURE, lit=0, badge="HOLD_SAFE", run=PENDING, dim=True, hatch=False, panel=False,
        why=PENDING_WHY, small=True)),
    ("7b", "restart pressed, echo pending", "frame=11&pressed=1", dict(
        source=RECORDED, lit=0, badge="RELAX_SAFE", run=PENDING, dim=True, hatch=False, panel=False,
        why=PENDING_WHY)),
    ("8", "new run", "frame=12&pressed=1", dict(
        source=RECORDED, lit=1, badge="ACTIVE", run="RUNNING", dim=False, hatch=False, panel=False,
        dividers=["Trial 8 started"], trial="Trial 8", small=True, lost=LOST, denied=DENIED,
        kinds=["event", "lost", "late", "denied", "divider"],
        order=[LOST, "Target changed", "Command rejected", DENIED, "Trial 8 started", "28 010"])),
    ("9", "lost range, wrist chip", "frame=5", dict(
        source=FIXTURE, lit=5, cue=False, small=True, badge="ACTIVE", run="RUNNING", dim=False, hatch=False, panel=False,
        incident="Events 4–9 lost; current incident not known", lost=LOST, denied=DENIED, late=[],
        order=["Recovered", LOST, DENIED])),
    ("10", "late batch, deadline", "frame=7", dict(
        source=FIXTURE, lit=2, cue=True, badge="HOLD_SAFE", run="RUNNING", dim=False, hatch=False, panel=False,
        incident="Command deadline expired; grip retained", lost=LOST, denied=DENIED,
        late=["19 480  Target changed" + LATE, "20 310  Command rejected" + LATE],
        order=[LOST, "19 480", "20 310", DENIED, "Entered hold"])),
    ("6d", "running replay", "frame=5&replay=1", dict(
        source=REPLAY, replay=True, lit=5, cue=False, small=True, badge="ACTIVE", run="RUNNING",
        dim=False, hatch=False, panel=False)),
    ("6e", "stale replay", "frame=5&replay=1&age=3", dict(
        source="TELEMETRY REPLAY · STALE 3 s", replay=True, lit=None, cue=False, last="Last confirmed: ACTIVE, 3 s ago",
        run="RUNNING", dim=True, hatch=True, panel=False)),
    ("6f", "replay, recording ended", "frame=5&replay=1&recording=ended", dict(
        source="TELEMETRY REPLAY · ENDED", replay=True, lit=None, cue=False, last="Last confirmed: ACTIVE, 0 s ago",
        run="RUNNING", dim=True, hatch=False, panel=False, outline=True, small=True)),
    ("6g", "replay, recording incomplete", "frame=5&replay=1&recording=incomplete", dict(
        source="TELEMETRY REPLAY · RECORDING INCOMPLETE", replay=True, lit=None, cue=False,
        last="Last confirmed: ACTIVE, 0 s ago", run="RUNNING", dim=True, hatch=False, panel=False, outline=True,
        small=True)),
    ("6h", "replay disconnected", "frame=9&replay=1", dict(
        source="TELEMETRY REPLAY · DISCONNECTED", replay=True, lit=None, last="Last confirmed: HOLD_SAFE, 1 s ago",
        run="FAILED: " + REASON, dim=True, hatch=False, panel=True, reason=REASON, restart_disabled=True,
        outline=True, small=True)),
    ("6i", "replay, 2 lines skipped", "frame=5&replay=1&recskipped=2", dict(
        source=REPLAY, replay=True, lit=5, cue=False, small=True, badge="ACTIVE", run="RUNNING",
        dim=False, hatch=False, panel=False, recording_row="2 lines skipped by the bridge · not shown")),
    ("11", "mode cue held", "frame=7&age=0.5", dict(
        source=FIXTURE, lit=2, cue=True, badge="HOLD_SAFE", run="RUNNING", dim=False, hatch=False,
        panel=False)),
    ("12", "mode cue settled", "frame=8&age=0.5", dict(
        source=FIXTURE, lit=0, cue=False, badge="HOLD_SAFE", run="FAILED: " + REASON, dim=False,
        hatch=False, panel=True, reason=REASON, restart_disabled=False, why=FAILED_WHY)),
    ("13", "mode change, then stale", "frame=7&age=2", dict(
        source="STALE · 2 s", last="Last confirmed: HOLD_SAFE, 2 s ago", run="RUNNING", lit=None,
        cue=False, dim=True, hatch=True, panel=False, why=STALE_WHY)),
]

# Fault toolbar (DD-8), in DOM order: label, is a request built for it.
FAULTS = [("Kill classifier", True), ("Freeze classifier", True), ("Flood CPU", True),
          ("Add sensor noise", True), ("Flatline sensor", True), ("Send rogue command", False)]
NOT_BUILT = "not built yet"
BUSY = "another request is waiting for its answer"
REJECTED = "rejected: sensor fault active"
NOISE_7 = {"path": "/fault/noise", "body": {"runId": 7}}
KILL_7 = {"path": "/fault/kill-classifier", "body": {"runId": 7, "classifier": 1}}
FLOOD_7 = {"path": "/fault/flood", "body": {"runId": 7}}
# Rows for the toolbar alone: (row, name, switches, want). Keys of want: why as in ROWS; focus
# (the button ?focus names: its reason, if it has one, is in its state line); states ({key:
# state line text}, every other line empty); request and requests (the last request built and
# how many); like (a row of ROWS whose incident, events, status texts and classes must be
# equal; with requests=0 also the toolbar and the announcements: the key changed nothing).
FAULT_ROWS = [
    ("f-focus-enabled", "focus on a button that may be pressed", "frame=1&focus=1", dict(focus=1)),
    ("f-focus-not-built", "focus on Send rogue command", "frame=1&focus=6", dict(focus=6)),
    ("f-focus-waiting", "focus, run waiting", "frame=0&focus=2", dict(why=WAITING_WHY, focus=2)),
    ("f-focus-stale", "focus, stale", "frame=1&age=3&focus=2", dict(why=STALE_WHY, focus=2)),
    ("f-focus-disconnected", "focus, disconnected", "frame=6&focus=2", dict(why=CLOSED_WHY, focus=2)),
    ("f-focus-failed", "focus, run failed", "frame=8&focus=2", dict(why=FAILED_WHY, focus=2)),
    ("f-focus-pending", "focus, restart pressed", "frame=8&pressed=1&focus=2", dict(why=PENDING_WHY, focus=2)),
    ("f-requested", "key 4", "frame=1&fault=4", dict(why=BUSY, states={4: "requested"}, request=NOISE_7, requests=1)),
    ("f-requested-focus", "key 4, focus on its button", "frame=1&fault=4&focus=4",
     dict(why=BUSY, focus=4, states={4: "requested"}, request=NOISE_7, requests=1)),
    ("f-kill", "key 1", "frame=1&fault=1", dict(why=BUSY, states={1: "requested"}, request=KILL_7, requests=1)),
    ("f-flood", "key 3", "frame=1&fault=3", dict(why=BUSY, states={3: "requested"}, request=FLOOD_7, requests=1)),
    ("f-ack", "key 4, acknowledged", "frame=1&fault=4&answer=ack&age=0.5",
     dict(states={4: "acknowledged"}, request=NOISE_7, requests=1, like="1")),
    ("f-reject", "key 4, rejected", "frame=1&fault=4&answer=reject&age=0.5",
     dict(states={4: REJECTED}, request=NOISE_7, requests=1, like="1")),
    ("f-none", "key 4, no answer after 6 s", "frame=7&fault=4&answer=none",
     dict(states={4: "no answer"}, request=NOISE_7, requests=1, like="10")),
    ("f-key-not-built", "key 6", "frame=1&fault=6", dict(requests=0, like="1")),
    ("f-key-waiting", "key 4, run waiting", "frame=0&fault=4", dict(why=WAITING_WHY, requests=0, like="2")),
    ("f-key-replay", "key 4, replay", "frame=5&fault=4&replay=1", dict(replay=True, requests=0, like="6d")),
]


def fault_problems(p, want, base=None):
    """The fault toolbar of a probe against a row of ROWS or FAULT_ROWS; `base`: the probe of
    the row named by want["like"]."""
    bad = []

    def same(name, got, exp):
        if got != exp:
            bad.append(f"{name} {got!r}, expected {exp!r}")

    faults = p["faults"]
    same("fault labels", [f["label"] for f in faults], [label for label, _ in FAULTS])
    same("fault keys", [(f["key"], f["shortcut"]) for f in faults], [(str(i), str(i)) for i in range(1, 7)])
    same("state lines named by their buttons", [f["describedBy"] for f in faults], [f["stateId"] for f in faults])
    same("fault buttons disabled natively", [f["nativeDisabled"] for f in faults], [False] * 6)
    same("requests built", p["faultRequests"], want.get("requests", 0))
    same("last request", p["faultRequest"], want.get("request"))
    if base is not None:
        same("incident as without the key", p["incident"], base["incident"])
        same("events as without the key", p["events"], base["events"])
        same("classes as without the key", p["classes"], base["classes"])
        same("status texts as without the key", {k: v["text"] for k, v in p["status"].items()},
             {k: v["text"] for k, v in base["status"].items()})
        if want.get("requests", 0) == 0:
            same("toolbar as without the key", faults, base["faults"])
            same("announcements as without the key", p["a11y"]["live"]["log"], base["a11y"]["live"]["log"])
    if want.get("replay"):
        same("fault buttons rendered", [f["rendered"] for f in faults], [False] * 6)
        return bad
    reasons = [want.get("why") if built else NOT_BUILT for _, built in FAULTS]
    same("fault reasons", [f["reason"] for f in faults], reasons)
    same("fault buttons disabled", [f["disabled"] for f in faults], [r is not None for r in reasons])
    states = [want.get("states", {}).get(i, "") for i in range(1, 7)]
    focus = want.get("focus")
    shown = [False] * 6
    if focus and reasons[focus - 1] is not None and states[focus - 1] != "requested":
        states[focus - 1] = reasons[focus - 1]
        shown[focus - 1] = True
    same("state lines", [f["state"] for f in faults], states)
    same("reason shown", [f["reasonShown"] for f in faults], shown)
    same("focus", p["activeElement"], FAULTS[focus - 1][0] if focus else None)
    region = p["regions"]["region-faults"]
    edge = None
    for f in faults:
        for part in ("box", "buttonBox", "stateBox"):
            if not inside(f[part], region):
                bad.append(f'{f["label"]}: {part} leaves the fault toolbar')
        if f["statePx"] < 18:
            bad.append(f'{f["label"]}: state line {f["statePx"]:g} px')
        if f["stateBox"]["y"] + EPS < f["buttonBox"]["y"] + f["buttonBox"]["h"]:
            bad.append(f'{f["label"]}: state line not beneath its button')
        if f["stateCut"]:
            bad.append(f'{f["label"]}: state line {f["state"]!r} is cut')
        if edge is not None and f["box"]["x"] + EPS < edge:
            bad.append(f'{f["label"]}: overlaps the cell before it')
        edge = f["box"]["x"] + f["box"]["w"]
    small = p["smallestText"]
    if small is None or small["px"] < 18:
        bad.append(f"smallest text {small}")
    return bad


def event_problems(p, want):
    """Event list and incident sentence against the event keys of a table row."""
    bad = []
    rows = p["events"]
    texts = [r["text"] for r in rows]
    if "incident" in want and p["incident"] != want["incident"]:
        bad.append(f"incident {p['incident']!r}, expected {want['incident']!r}")
    if "lost" in want:
        got = [r["text"] for r in rows if "lost" in r["classes"]]
        if got != [want["lost"]]:
            bad.append(f"lost rows {got!r}")
    if "denied" in want:
        got = [r["text"] for r in rows if "denied" in r["classes"]]
        if len(got) != 1 or not got[0].endswith(want["denied"]):
            bad.append(f"DENIED rows {got!r}")
    if "late" in want:
        got = [r["text"] for r in rows if "late" in r["classes"]]
        if got != want["late"]:
            bad.append(f"late rows {got!r}, expected {want['late']!r}")
        unmarked = [t for t in texts if t.endswith("late") and t not in got]
        if unmarked:
            bad.append(f"late text without the late class {unmarked!r}")
    for kind in want.get("kinds", []):
        if not any(kind in r["classes"] for r in rows):
            bad.append(f"no row of kind {kind}")
    if "order" in want:
        at = [next((i for i, t in enumerate(texts) if part in t), None) for part in want["order"]]
        if None in at or at != sorted(at) or len(set(at)) != len(at):
            bad.append(f"row order {at} for {want['order']!r} in {texts!r}")
    box, region = p["eventsBox"], p["regions"]["region-diagnostics"]
    if (box["x"] < region["x"] - EPS or box["x"] + box["w"] > region["x"] + region["w"] + EPS or
            box["y"] + box["h"] > region["y"] + region["h"] + EPS):
        bad.append("event list leaves the diagnostics region")
    if p["scrollWidth"] > W or p["scrollHeight"] > H:
        bad.append(f"page scrolls {p['scrollWidth']}x{p['scrollHeight']}")
    return bad


def inside(b, region):
    return (b["x"] >= region["x"] - EPS and b["y"] >= region["y"] - EPS and
            b["x"] + b["w"] <= region["x"] + region["w"] + EPS and
            b["y"] + b["h"] <= region["y"] + region["h"] + EPS)


def identity_problems(p, want):
    """Header, fixed chips, gesture chips, replay watermark and mode cue against a table row."""
    st = p["status"]
    hand = p["regions"]["region-hand"]
    bad = []

    def same(name, got, exp):
        if got != exp:
            bad.append(f"{name} {got!r}, expected {exp!r}")

    same("header", st["header-line"]["text"], HEADER)
    same("header shown", st["header-line"]["rendered"], True)
    same("fixed chips", p["fixedChips"], FIXED_CHIPS)
    if not inside(st["header-line"]["box"], p["regions"]["region-source"]):
        bad.append("header leaves the source bar")

    replay = want.get("replay", False)
    same("fault buttons rendered", p["faultsRendered"], 0 if replay else 6)
    wm = p["watermark"]
    same("watermark shown", wm["rendered"], replay)
    if replay:
        same("watermark", wm["text"], REPLAY)
        if not inside(wm["box"], hand):
            bad.append("watermark leaves the hand region")
        for name in ("mode-badge", "run-line", "force-value"):
            if st[name]["rendered"] and overlap(wm["box"], st[name]["box"]):
                bad.append(f"watermark covers {name}")

    chips = p["gestureChips"]
    same("gesture chips", [c["text"] for c in chips], GESTURES)
    same("lit chips", [i for i, c in enumerate(chips) if c["lit"]],
         [] if want["lit"] is None else [want["lit"]])
    if not all(inside(c["box"], hand) for c in chips):
        bad.append("gesture chips leave the hand region")
    if any(overlap(c["box"], p["handBox"]) for c in chips):
        bad.append("gesture chips overlap the hand")
    same("caption", st["gesture-caption"]["text"], CAPTION)
    same("caption shown", st["gesture-caption"]["rendered"], want["lit"] == 5)
    if want["lit"] == 5 and not inside(st["gesture-caption"]["box"], hand):
        bad.append("caption leaves the hand region")

    # live: badge and hand-region border carry the mode colour; otherwise the border is a hairline
    # only while the run is Running; else the badge keeps its word without a fill, muted, and
    # the border is muted with it
    if "badge" in want and want["run"] == "RUNNING":
        if p["badgeBackground"] in (p["hairlineColour"], "rgba(0, 0, 0, 0)"):
            bad.append(f"badge background {p['badgeBackground']} is not a mode colour")
        same("hand border colour", p["handBorderColour"], p["badgeBackground"])
    elif "badge" in want:
        same("badge background", p["badgeBackground"], "rgba(0, 0, 0, 0)")
        same("badge word colour", [t["colour"] for t in p["a11y"]["texts"] if t["element"] == "#mode-badge"],
             [p["mutedColour"]])
        same("hand border colour", p["handBorderColour"], p["mutedColour"])
    else:
        same("hand border colour", p["handBorderColour"], p["hairlineColour"])
    if "cue" in want:
        same("mode-cue class", "mode-cue" in p["classes"], want["cue"])
    same("badge transition", (p["badgeTransition"], p["badgeTransitionProperty"]), ("0.2s", "border-color"))
    same("hand region transition", p["handRegionTransition"], "0.2s")
    same("incident sentence transition", p["incidentTransition"], "0s")
    return bad


def row_problems(p, want):
    """Differences between a probe and a table row, as a list of short texts."""
    st = p["status"]
    bad = []

    def same(name, got, exp):
        if got != exp:
            bad.append(f"{name} {got!r}, expected {exp!r}")

    same("source bar", st["source-status"]["text"], want["source"])
    if want.get("replay") and not st["source-status"]["text"].startswith("TELEMETRY REPLAY"):
        bad.append(f'replay bar {st["source-status"]["text"]!r} does not start with TELEMETRY REPLAY')
    same("recording row", [r[1] for r in p["diagnostics"] if r[0] == "Recording"],
         [want["recording_row"]] if "recording_row" in want else [])
    same("source bar shown", st["source-status"]["rendered"], True)
    if "badge" in want:
        same("badge", st["mode-badge"]["text"], want["badge"])
        same("badge shown", st["mode-badge"]["rendered"], True)
        same("last-confirmed shown", st["mode-last"]["rendered"], False)
    else:
        same("last confirmed", st["mode-last"]["text"], want["last"])
        same("last-confirmed shown", st["mode-last"]["rendered"], True)
        same("badge shown", st["mode-badge"]["rendered"], False)
    same("run line", st["run-line"]["text"], want["run"])
    same("run line shown", st["run-line"]["rendered"], True)
    same("hand dimmed", p["handOpacity"] < 1, want["dim"])
    same("hand hatched", st["hand-hatch"]["rendered"], want["hatch"])
    same("fail panel shown", st["fail-reason"]["rendered"], want["panel"])
    same("restart button shown", st["restart"]["rendered"], want["panel"])
    if want["panel"]:
        same("fail reason", st["fail-reason"]["text"], want["reason"])
        same("restart text", st["restart"]["text"], "Restart simulated trial")
        same("restart disabled", p["restartDisabled"], want["restart_disabled"])
    bad += fault_problems(p, want)
    same("dividers", p["dividers"], want.get("dividers", []))
    if "trial" in want:
        same("trial", st["trial"]["text"], want["trial"])
    if want.get("outline"):
        same("source-disconnected class", "source-disconnected" in p["classes"], True)
    if want.get("small"):
        small = p["smallestText"]
        if small is None or small["px"] < 18:
            bad.append(f"smallest text {small}")
    # nothing in the hand region may leave it or cover the hand
    hand = p["regions"]["region-hand"]
    for name in ("mode-badge", "mode-last", "run-line", "fail-reason", "restart", "trial"):
        b = st[name]["box"]
        if not st[name]["rendered"]:
            continue
        if (b["x"] < hand["x"] - EPS or b["y"] < hand["y"] - EPS or
                b["x"] + b["w"] > hand["x"] + hand["w"] + EPS or
                b["y"] + b["h"] > hand["y"] + hand["h"] + EPS):
            bad.append(f"{name} leaves the hand region")
        if overlap(b, p["handBox"]):
            bad.append(f"{name} overlaps the hand")
    return bad


# Accessibility (DD-10).

BODY_RATIO, LARGE_RATIO, RING_RATIO = 4.5, 3.0, 3.0
# Large status text (3:1); every other text is body text (4.5:1).
LARGE_TEXT = ("#mode-badge", "#force-value", "#incident-sentence", "#watermark", "#source-status")
FAULT_STOPS = [f'#region-faults button "{label}"' for label, _ in FAULTS]
MOVING = ["#mode-badge", "#region-hand"]     # the two 200 ms border colours of DD-11, nothing else
SOURCE_SAID = {FIXTURE: "Source: live, fixture input", RECORDED: "Source: live, recorded EMG input",
               REPLAY: "Telemetry replay", "DISCONNECTED": "Source: disconnected"}
REPLAY_SAID = {REPLAY: "Telemetry replay", "TELEMETRY REPLAY · ENDED": "Telemetry replay ended",
               "TELEMETRY REPLAY · RECORDING INCOMPLETE": "Telemetry replay: recording incomplete",
               "TELEMETRY REPLAY · DISCONNECTED": "Telemetry replay: disconnected"}
PENDING_SAID = "Run waiting: reset not yet confirmed"
# What the scripted session announces, by script index (?steps=1 renders after every entry;
# ?pressed=1 presses the button at 8, hence the second text there).
SESSION_SAID = {
    0: ["Source: live, fixture input. Mode: RELAX_SAFE. Run waiting"],
    1: ["Mode: ACTIVE. Trial 7 started"],
    3: ["Source: stale"],
    5: ["Source: live, fixture input"],
    6: ["Source: disconnected"],
    7: ["Source: live, fixture input. Mode: HOLD_SAFE"],
    8: ["Run failed: " + REASON, PENDING_SAID],
    9: ["Source: disconnected"],
    10: ["Source: live, fixture input"],
    11: ["Source: live, recorded EMG input. Mode: RELAX_SAFE"],
    12: ["Mode: ACTIVE. Trial 8 started"],
}


def session_said(last, pressed=True):
    out = []
    for i in range(last + 1):
        out += SESSION_SAID.get(i, [])[:None if pressed else 1]
    return out


# (name, switches, expected texts in order)
SAID_RUNS = [
    ("whole session, restart pressed", "frame=12&pressed=1&steps=1", session_said(12)),
    ("failed, then 3 s without a frame", "frame=8&age=3&steps=1", session_said(8, pressed=False) + ["Source: stale"]),
    ("replay", "frame=5&replay=1&steps=1",
     ["Telemetry replay. Mode: RELAX_SAFE. Run waiting", "Mode: ACTIVE. Trial 7 started",
      "Telemetry replay: stale", "Telemetry replay"]),
    # Key 4 at script index 1; the script's answer is due at index 2, "no answer" at index 7.
    ("key 4, acknowledged", "frame=5&fault=4&answer=ack&steps=1",
     session_said(1) + ["Add sensor noise: requested", "Add sensor noise: acknowledged"] + session_said(5)[2:]),
    ("key 4, rejected", "frame=5&fault=4&answer=reject&steps=1",
     session_said(1) + ["Add sensor noise: requested", "Add sensor noise: rejected, sensor fault active"]
     + session_said(5)[2:]),
    ("key 4, no answer", "frame=7&fault=4&answer=none&steps=1",
     session_said(1) + ["Add sensor noise: requested"] + session_said(6)[2:]
     + [SESSION_SAID[7][0] + ". Add sensor noise: no answer"]),
    ("key 4 in replay", "frame=5&fault=4&replay=1&steps=1",
     ["Telemetry replay. Mode: RELAX_SAFE. Run waiting", "Mode: ACTIVE. Trial 7 started",
      "Telemetry replay: stale", "Telemetry replay"]),
]
HAIRLINE = ("frame=1&hairline=trial", "#trial")    # the contrast check must report this element
CALM_ROWS = [REDUCED_MOTION, "frame=8"]            # runs with reduced motion
NARROW_W, WIDE_W, NARROW_H = 1279, 1280, 900
NARROW_ROWS = [("running", "frame=1", dict(source=FIXTURE, run="RUNNING", panel=False)),
               ("failed", "frame=8", dict(source=FIXTURE, run="FAILED: " + REASON, panel=True, restart_disabled=False)),
               ("replay", "frame=5&replay=1", dict(source=REPLAY, replay=True, run="RUNNING", panel=False))]
# Below 1280 px, top to bottom (DD-10: status, hand, incident, controls, diagnostics).
STACK_GROUPS = [("status", ["region-source", "mode-row", "run-row"]),
                ("hand", ["hand-stage", "gesture-block", "force-row"]),
                ("incident", ["region-incident"]),
                ("controls", ["fail-panel", "region-faults"]),
                ("diagnostics", ["region-diagnostics"])]


def colour(text):
    """(r, g, b, alpha) of a computed colour, as Chromium prints it."""
    m = re.fullmatch(r"rgba?\(([^)]*)\)", text.strip())
    if not m:
        raise ValueError(f"colour {text!r} not understood")
    parts = [float(x) for x in re.split(r"[,/\s]+", m.group(1).strip())]
    return (parts[0], parts[1], parts[2], parts[3] if len(parts) > 3 else 1.0)


def paint(top, alpha, base):
    return tuple(t * alpha + b * (1 - alpha) for t, b in zip(top[:3], base))


def luminance(rgb):
    """WCAG 2.x relative luminance."""
    lin = [c / 255 for c in rgb]
    lin = [c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4 for c in lin]
    return 0.2126 * lin[0] + 0.7152 * lin[1] + 0.0722 * lin[2]


def contrast(a, b):
    hi, lo = sorted((luminance(a), luminance(b)), reverse=True)
    return (hi + 0.05) / (lo + 0.05)


def backdrop(layers):
    """The colour behind an element: its layers (nearest first) painted from the canvas up. A
    striped background counts as its lighter stripe."""
    base = (255.0, 255.0, 255.0)
    for layer in reversed(layers):
        c = colour(layer["colour"])
        base = paint(c, c[3] * layer["opacity"], base)
        if layer["image"] != "none":
            stops = [colour(m) for m in re.findall(r"rgba?\([^)]*\)", layer["image"])]
            if not stops:
                raise ValueError(f"background {layer['image']!r} not understood")
            base = max((paint(c, c[3] * layer["opacity"], base) for c in stops), key=luminance)
    return base


def contrast_problems(p):
    """Returns (problems, lowest), lowest = {"body": (ratio, element), "large": (ratio, element)}."""
    bad, lowest = [], {}
    for t in p["a11y"]["texts"]:
        kind = "large" if t["element"].startswith(LARGE_TEXT) else "body"
        need = LARGE_RATIO if kind == "large" else BODY_RATIO
        if t["covered"]:
            bad.append(f'{t["element"]} lies under {", ".join(t["covered"])}')
        try:
            ground = backdrop(t["layers"])
            c = colour(t["colour"])
            ratio = contrast(paint(c, c[3] * t["opacity"], ground), ground)
        except ValueError as error:
            bad.append(f'{t["element"]}: {error}')
            continue
        if kind not in lowest or ratio < lowest[kind][0]:
            lowest[kind] = (ratio, t["element"])
        if ratio < need:
            bad.append(f'contrast {t["element"]} {ratio:.2f}:1 ({kind} text, {need:g}:1)')
    return bad, lowest


def expected_stops(want):
    """Tab order of a row: source bar, restart when enabled, the six fault buttons left to right
    (a tab stop also when they may not be pressed; none in replay)."""
    stops = ["#source-status"]
    if want.get("panel") and not want.get("restart_disabled", True):
        stops.append("#restart")
    if not want.get("replay"):
        stops += FAULT_STOPS
    return stops


def a11y_problems(p, want, wide=True):
    """Waiting outline, tab stops and focus ring, live region and transitions against a row."""
    a = p["a11y"]
    bad = []

    def same(name, got, exp):
        if got != exp:
            bad.append(f"{name} {got!r}, expected {exp!r}")

    waiting = want["run"] in ("WAITING", PENDING)
    line = a["runLineOutline"]
    if waiting:
        if line["style"] != "solid" or line["width"] < 2 or line["colour"] != a["mutedColour"]:
            bad.append(f"waiting run line outline {line}, expected solid, 2 px or more, {a['mutedColour']}")
    else:
        same("run line outline", line["style"], "none")

    stops = a["tabStops"]
    same("tab order", [t["element"] for t in stops], expected_stops(want))
    same("tabindex values", sorted({t["tabIndex"] for t in stops}), [0])
    last_y = None
    for t in stops:
        ring, box = t["ring"], t["box"]
        if not t["focused"]:
            bad.append(f'{t["element"]} does not take focus')
        if ring["style"] != "solid" or ring["width"] < 2:
            bad.append(f'focus ring of {t["element"]}: {ring["style"]} {ring["width"]:g} px')
        try:
            c = colour(ring["colour"])[:3]
            surface = backdrop(ring["surface"])
            ground = backdrop(ring["surface"][-1:])
            for name, under in (("ground", ground), ("its surface", surface)):
                if contrast(c, under) < RING_RATIO:
                    bad.append(f'focus ring of {t["element"]} {contrast(c, under):.2f}:1 against {name}')
        except ValueError as error:
            bad.append(f'focus ring of {t["element"]}: {error}')
        if ring["clippedBy"]:
            bad.append(f'focus ring of {t["element"]} clipped by {", ".join(ring["clippedBy"])}')
        if box["x"] - ring["reach"] < 0 or box["y"] - ring["reach"] < 0 or (
                not wide and box["x"] + box["w"] + ring["reach"] > a["clientWidth"]):
            bad.append(f'focus ring of {t["element"]} leaves the page')
        if last_y is not None and box["y"] + EPS < last_y and box["y"] + box["h"] <= last_y + EPS:
            bad.append(f'{t["element"]} is drawn above the stop before it')
        last_y = box["y"]

    live = a["live"]
    same("live regions", (live["regions"], live["politeness"]), (["#live-region"], ["polite"]))
    if live["box"]["w"] > 1 or live["box"]["h"] > 1:
        bad.append(f"live region is drawn: {live['box']}")
    # One render per row (two more when the button is pressed): the last text names the source,
    # unless the press came last.
    said = (REPLAY_SAID.get(want["source"]) or ("Telemetry replay: stale" if "STALE" in want["source"] else None)
            ) if want["source"].startswith("TELEMETRY REPLAY") else (
        "Source: stale" if "STALE" in want["source"] else SOURCE_SAID[want["source"]])
    pressed = want["run"] == PENDING
    if (not live["text"].startswith(said) and not (pressed and live["text"] == PENDING_SAID)
            or live["log"][-1:] != [live["text"]] or (pressed and PENDING_SAID not in live["log"])):
        bad.append(f"live region {live['text']!r} (log {live['log']!r}), expected to start with {said!r}"
                   + (f", after {PENDING_SAID!r}" if pressed else ""))
    if re.search(r"\d s\b", " ".join(live["log"])):
        bad.append(f"an age was announced: {live['log']!r}")
    if wide:
        same("elements with a transition or animation", sorted(a["moving"]), MOVING)
    return bad


def stack_problems(p, want):
    """The stacked layout of a run below 1280 px."""
    a = p["a11y"]
    bad = []
    width = a["clientWidth"]
    if p["innerWidth"] != NARROW_W:
        bad.append(f"viewport {p['innerWidth']} px wide")
    if p["scrollWidth"] > width:
        bad.append(f"page scrolls sideways: {p['scrollWidth']} px in {width} px")
    boxes = {b["id"]: b for b in a["stack"]}
    floor = 0
    for _group, ids in STACK_GROUPS:
        for name in ids:
            b = boxes[name]
            shown = want["panel"] if name == "fail-panel" else True
            if b["rendered"] != shown:
                bad.append(f"{name} {'not ' if shown else ''}shown")
            if not b["rendered"]:
                continue
            box = b["box"]
            if box["y"] < floor - EPS:
                bad.append(f"{name} starts at {box['y']:g}, above the end of the part before it ({floor:g})")
            if box["x"] < -EPS or box["x"] + box["w"] > width + EPS:
                bad.append(f"{name} leaves the page sideways")
            floor = box["y"] + box["h"]
    stage = boxes["hand-stage"]["box"]
    for over in a["overStage"]:
        if over["rendered"] and not inside(over["box"], stage):
            bad.append(f"{over['id']} leaves the hand stage")
    same_watermark = [o["rendered"] for o in a["overStage"] if o["id"] == "watermark"] == [bool(want.get("replay"))]
    if not same_watermark:
        bad.append("watermark shown or hidden wrongly")
    small = p["smallestText"]
    if small is None or small["px"] < 18:
        bad.append(f"smallest text {small}")
    st = p["status"]
    if st["source-status"]["text"] != want["source"] or st["run-line"]["text"] != want["run"]:
        bad.append(f"texts {st['source-status']['text']!r}, {st['run-line']['text']!r}")
    return bad


# Live row.

NO_MODE = "MODE: NO DATA"
NO_PREDICTION = "prediction: no data"
NO_TELEMETRY = "bridge up · no telemetry connection"
REST_BONES = [150, 170, 220, 200, 140]      # drawn heights: thumb, index, middle, ring, little
CLOSED = [900, 900, 900, 450, 0]            # joint units; the outline loses 0.6 * joint / 900


class Cdp:
    """Enough of the DevTools protocol over a WebSocket to call one method at a time."""

    def __init__(self, url):
        host, port, path = re.match(r"ws://([^:/]+):(\d+)(/.*)", url).groups()
        self.sock = socket.create_connection((host, int(port)), timeout=20)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((f"GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\n"
                           f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
                           "Sec-WebSocket-Version: 13\r\n\r\n").encode())
        self.buf = b""
        while b"\r\n\r\n" not in self.buf:
            self.buf += self._recv()
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0] + b" ":
            raise OSError("no WebSocket upgrade: " + head.decode("utf-8", "replace")[:80])
        self.last_id = 0

    def _recv(self):
        chunk = self.sock.recv(65536)
        if not chunk:
            raise OSError("DevTools connection closed")
        return chunk

    def _take(self, n):
        while len(self.buf) < n:
            self.buf += self._recv()
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def _send(self, text):
        data = text.encode()
        n = len(data)
        size = (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n) if n < 65536
                else bytes([0x80 | 127]) + struct.pack(">Q", n))
        mask = os.urandom(4)
        self.sock.sendall(b"\x81" + size + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def _message(self):
        data = b""
        while True:
            first, second = self._take(2)
            n = second & 0x7F
            if n == 126:
                n = struct.unpack(">H", self._take(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", self._take(8))[0]
            payload = self._take(n)
            opcode = first & 0x0F
            if opcode == 8:
                raise OSError("DevTools connection closed")
            if opcode in (9, 10):
                continue
            data += payload
            if first & 0x80:
                return data.decode()

    def call(self, method, **params):
        self.last_id += 1
        self._send(json.dumps({"id": self.last_id, "method": method, "params": params}))
        while True:
            reply = json.loads(self._message())
            if reply.get("id") == self.last_id:
                if "error" in reply:
                    raise OSError(f"{method}: {reply['error']}")
                return reply["result"]


def telemetry_line(seq, **over):
    """A line as hand-sim writes it (hand-sim/telemetry.h)."""
    fields = {"v": 1, "seq": seq, "tNs": seq * 10_000_000, "runId": 0, "run": "Waiting", "gen": 0, "echo": 0,
              "joints": [0] * 5, "targets": [0] * 5, "force": 0, "limit": 300, "driven": False, "object": 500,
              "skipped": 0, "refused": 0}
    fields.update(over)
    return (json.dumps(fields, separators=(",", ":")) + "\n").encode()


class Sender(threading.Thread):
    """Plays hand-sim's part: the current pose every 20 ms, every second seq, until stop()."""

    def __init__(self, port):
        super().__init__(daemon=True)
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.pose = {}
        self.done = threading.Event()

    def run(self):
        seq = 1
        while not self.done.wait(0.02):
            self.sock.sendall(telemetry_line(seq, **self.pose))
            seq += 2

    def stop(self):
        self.done.set()
        self.join()
        self.sock.close()


def launcher_line(prefix, **fields):
    """A line as launcher -s writes it (launcher/status_lines.h)."""
    return prefix + " " + json.dumps(fields, separators=(",", ":")) + "\n"


class Launcher(threading.Thread):
    """Plays the launcher's part on the bridge's stdin: the same status line every 200 ms until
    stop(), and event lines when asked."""

    def __init__(self, pipe, **status):
        super().__init__(daemon=True)
        self.pipe = pipe
        self.lock = threading.Lock()
        self.status = dict(v=1, ms=0, tickMs=10, source="RecordedEmg", **status)
        self.done = threading.Event()

    def write(self, text):
        with self.lock:
            self.pipe.write(text)
            self.pipe.flush()

    def events(self, rows, lost=None):
        self.write(launcher_line("@events", v=1, ms=0, runId=self.status["runId"], run=self.status["run"],
                                 more=False, lost=lost, next=[0, 0], e=rows))

    def run(self):
        while True:
            self.write(launcher_line("@status", **self.status))
            if self.done.wait(0.2):
                return

    def stop(self):
        self.done.set()
        self.join()


LIVE_RECORDING = OUT_DIR / "live-recording.jsonl"
REPLAY_FILES = {name: OUT_DIR / f"replay-{name}.jsonl" for name in ("ended", "incomplete", "damaged-first", "damaged-lost")}


@contextlib.contextmanager
def chrome_page(chrome, url, posts=False):
    """Headless Chromium on `url` as (cdp, probe, wait). With `posts`, every POST the page makes
    through fetch is counted in window.postCount from the first script on."""
    with tempfile.TemporaryDirectory(prefix="dashboard-replay-") as profile:
        browser = subprocess.Popen(
            [chrome, "--headless", "--no-sandbox", "--disable-gpu", "--no-first-run", f"--user-data-dir={profile}",
             f"--window-size={W},{H}", "--force-device-scale-factor=1", "--remote-debugging-port=0", "about:blank"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            port_file = Path(profile) / "DevToolsActivePort"
            until = time.monotonic() + 30
            while not port_file.exists() or not port_file.read_text().strip():
                if time.monotonic() > until:
                    raise OSError("Chromium opened no DevTools port")
                time.sleep(0.05)
            port = int(port_file.read_text().split()[0])
            cdp = None
            while cdp is None:
                with urllib.request.urlopen(f"http://127.0.0.1:{port}/json/list", timeout=10) as reply:
                    pages = [t for t in json.load(reply) if t.get("type") == "page"]
                if pages:
                    cdp = Cdp(pages[0]["webSocketDebuggerUrl"])
                elif time.monotonic() > until:
                    raise OSError("Chromium shows no page")
                else:
                    time.sleep(0.05)
            if posts:
                cdp.call("Page.enable")
                cdp.call("Page.addScriptToEvaluateOnNewDocument", source=(
                    "window.postCount = 0; const f = window.fetch;"
                    "window.fetch = (u, o) => { if (o && o.method === 'POST') window.postCount += 1; return f(u, o); };"))
            cdp.call("Page.navigate", url=url)

            def probe():
                value = cdp.call("Runtime.evaluate", returnByValue=True,
                                 expression="JSON.stringify(window.probeNow ? window.probeNow() : null)")
                return json.loads(value["result"].get("value") or "null")

            def wait(test, seconds=40, seen=None):
                """The first probe that passes `test`, or None; every bar text met goes into `seen`."""
                until = time.monotonic() + seconds
                while time.monotonic() < until:
                    p = probe()
                    if p is not None:
                        if seen is not None:
                            bar = p["status"]["source-status"]["text"]
                            if not seen or seen[-1] != bar:
                                seen.append(bar)
                        if test(p):
                            return p
                    time.sleep(0.03)
                return None

            yield cdp, probe, wait
        finally:
            browser.kill()
            browser.wait()


def replay_variants(rec):
    """The segment of the check's recording from the supervisor step (the telemetry connection
    before its first events line, to the late batch), times counted from its start, as four
    files: with its end line, without it, the first events line damaged, the line with the lost
    range and the late batch damaged. Returns the problems found in the recording itself."""
    bad = []
    lines = rec.read_text().splitlines()
    records = [json.loads(text) for text in lines]
    if records[-1].get("kind") != "end":
        return [f"recording: last line {lines[-1][:60]!r}, not the end line"]
    events = [i for i, r in enumerate(records) if r.get("kind") == "events"]
    late = next((i for i in events if records[i]["message"].get("lateMs")), None)
    if late is None or not events:
        return ["recording: no events line with a late batch"]
    start = max(i for i in range(events[0]) if records[i].get("kind") == "mark" and
                records[i].get("what") == "telemetry connected")
    shift = records[start]["t"]
    seg = []
    for i in range(start, late + 1):
        r = dict(records[i], t=records[i]["t"] - shift)
        seg.append(json.dumps(r, separators=(",", ":")))
    end = json.dumps({"t": json.loads(seg[-1])["t"] + 5, "kind": "end"}, separators=(",", ":"))
    first_ev = next(i for i in events if i >= start) - start
    head = lines[0]
    REPLAY_FILES["ended"].write_text("\n".join([head] + seg + [end]) + "\n")
    REPLAY_FILES["incomplete"].write_text("\n".join([head] + seg) + "\n")
    damaged = list(seg)
    damaged[first_ev] = damaged[first_ev][:len(damaged[first_ev]) // 2]
    REPLAY_FILES["damaged-first"].write_text("\n".join([head] + damaged + [end]) + "\n")
    damaged = list(seg)
    damaged[-1] = damaged[-1][:len(damaged[-1]) // 2]
    REPLAY_FILES["damaged-lost"].write_text("\n".join([head] + damaged + [end]) + "\n")
    return bad


def recording_problems(chrome, rec, live_rows, live_incident):
    """UI3's check on a recording: what the live step showed (lost range, late batch, row order,
    incident sentence) is shown again from a replay of the recording, and the page says how the
    recording ended or what it lacks."""
    bad = replay_variants(rec)
    if bad:
        return bad
    late_rows = [t for t in live_rows if t.endswith("late")]

    def serve(path):
        return subprocess.Popen([sys.executable, str(ROOT / "host" / "bridge.py"), "--replay", str(path),
                                 "--http-port", "0"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)

    def url_of(replay):
        replay.stdout.readline()
        return replay.stdout.readline().split()[1] + "&probe=1"

    def rows(p):
        return [r["text"] for r in p["events"]]

    def feed_row(p):
        return dict(map(tuple, p["diagnostics"])).get("Feed")

    def recording_rows(p):
        return [r[1] for r in p["diagnostics"] if r[0] == "Recording"]

    def common(step, p, bar):
        out = []
        if p["status"]["source-status"]["text"] != bar:
            out.append(f"{step}: source bar {p['status']['source-status']['text']!r}, expected {bar!r}")
        if [f["rendered"] for f in p["faults"]] != [False] * 6:
            out.append(f"{step}: a fault button is shown")
        if p["restartDisabled"] is not True:
            out.append(f"{step}: restart not disabled")
        if p["faultRequests"] != 0:
            out.append(f"{step}: {p['faultRequests']} fault requests built")
        if "replay" not in p["classes"]:
            out.append(f"{step}: no replay class (watermark)")
        return out

    def run(name, bar, feed_words, recorded=None, same_rows=None, same_incident=False, reopen=False,
            shot_name=None):
        out = []
        step = f"recording {name}"
        replay = serve(REPLAY_FILES[name])
        try:
            with chrome_page(chrome, url_of(replay), posts=True) as (cdp, probe, wait):
                seen = []
                p = wait(lambda p: p["status"]["source-status"]["text"] == bar, seen=seen)
                if p is None:
                    return [f"{step}: bar never {bar!r}; saw {seen!r}"]
                replayed = seen[next((i for i, t in enumerate(seen) if t.startswith("TELEMETRY REPLAY")), 0):]
                if "TELEMETRY REPLAY" not in seen:
                    out.append(f"{step}: no TELEMETRY REPLAY while playing; saw {seen!r}")
                if not all(t.startswith("TELEMETRY REPLAY") for t in replayed):
                    out.append(f"{step}: a replay bar not starting with TELEMETRY REPLAY: {seen!r}")
                time.sleep(0.3)
                p = probe()
                out += common(step, p, bar)
                if feed_row(p) != feed_words:
                    out.append(f"{step}: Feed row {feed_row(p)!r}, expected {feed_words!r}")
                if recording_rows(p) != ([recorded] if recorded else []):
                    out.append(f"{step}: Recording row {recording_rows(p)!r}, expected {recorded!r}")
                if same_rows is not None and rows(p) != same_rows:
                    out.append(f"{step}: rows {rows(p)!r}, expected {same_rows!r}")
                if same_incident and p["incident"] != live_incident:
                    out.append(f"{step}: incident {p['incident']!r}, expected {live_incident!r}")
                if p["smallestText"] is None or p["smallestText"]["px"] < 18:
                    out.append(f"{step}: smallest text {p['smallestText']}")
                if shot_name:
                    path = OUT_DIR / shot_name
                    if path.exists():
                        path.unlink()
                    path.write_bytes(base64.b64decode(cdp.call("Page.captureScreenshot", format="png")["data"]))
                # the page cannot know it is a replay before its first frame: what it said until then is the live feed's
                said = p["a11y"]["live"]["log"]
                said = said[next((i for i, t in enumerate(said) if t.startswith("Telemetry replay")), 0):]
                sentence = {"TELEMETRY REPLAY · ENDED": "Telemetry replay ended",
                            "TELEMETRY REPLAY · RECORDING INCOMPLETE": "Telemetry replay: recording incomplete"}[bar]
                if sentence not in " ".join(said) or any("Source:" in t for t in said):
                    out.append(f"{step}: announcements {said!r}")
                if bar.endswith("INCOMPLETE"):     # no age counts for ever
                    time.sleep(2)
                    again = probe()["status"]["source-status"]["text"]
                    if again != bar:
                        out.append(f"{step}: after 2 s the bar reads {again!r}")
                if reopen:
                    # a sleep of the check's own, then the page joins again: the bridge hands it the
                    # held events as a late client; the lateness it shows is the recorded one
                    time.sleep(1.5)
                    cdp.call("Runtime.evaluate", expression="window.probeReopenStream()")
                    p = wait(lambda p: p["status"]["source-status"]["text"] == bar, seconds=15)
                    if p is None:
                        out.append(f"{step}: after the stream was opened again the bar never read {bar!r}")
                    else:
                        time.sleep(0.3)
                        p = probe()
                        if rows(p) != same_rows:
                            out.append(f"{step}: rows after joining again {rows(p)!r}, expected {same_rows!r}")
                posted = cdp.call("Runtime.evaluate", returnByValue=True, expression="window.postCount")
                if posted["result"].get("value") != 0:
                    out.append(f"{step}: the page sent {posted['result'].get('value')!r} POST requests")
        except (OSError, ValueError, KeyError, TypeError, IndexError) as error:
            out.append(f"{step}: {type(error).__name__}: {error}")
        finally:
            replay.kill()
            replay.wait()
        return out

    if [t for t in live_rows if "lost" in t] != [LOST] or len(late_rows) != 2:
        return [f"recording: the live rows {live_rows!r} hold no lost range and two late rows"]
    bad += run("ended", "TELEMETRY REPLAY · ENDED", "recording ended", same_rows=live_rows, same_incident=True,
               reopen=True, shot_name="state-replay-ended.png")
    bad += run("incomplete", "TELEMETRY REPLAY · RECORDING INCOMPLETE", "recording stops without its end line",
               same_rows=live_rows, same_incident=True, shot_name="state-replay-incomplete.png")
    one = "1 line skipped by the bridge · not shown"
    bad += run("damaged-first", "TELEMETRY REPLAY · ENDED", "recording ended", recorded=one,
               same_rows=live_rows[2:],
               shot_name="state-replay-skipped.png")
    # the first events line is damaged: its two rows are gone and the rest is as it was; then the line that
    # held the lost range and the late batch: those rows are gone, nothing stands in their place
    bad += run("damaged-lost", "TELEMETRY REPLAY · ENDED", "recording ended", recorded=one, same_rows=live_rows[:2])
    return bad


def live_problems(chrome):
    """Runs the live row. Returns (problems, text shown on a pass)."""
    bad = []

    def same(step, name, got, exp):
        if got != exp:
            bad.append(f"{step}: {name} {got!r}, expected {exp!r}")

    # The restart command of this row appends a line to a file, so the row can count restarts.
    work = tempfile.TemporaryDirectory(prefix="dashboard-restart-")
    sent_file = Path(work.name) / "sent"
    script = Path(work.name) / "restart.py"
    reject_file = Path(work.name) / "reject"     # while it exists the command plays a launcher's rejection
    script.write_text("import os, sys\n"
                      "if os.path.exists(sys.argv[2]):\n"
                      "    print('rejected: ' + open(sys.argv[2]).read())\n"
                      "    sys.exit(1)\n"
                      "open(sys.argv[1], 'a').write('restart\\n')\nprint('accepted')\n")
    sent = lambda: sent_file.read_text().count("\n") if sent_file.exists() else 0
    # The fault command of this row writes its words (action, run id, classifier) to a file,
    # then plays the launcher: accepted; a rejection while the reject file exists; no end
    # while the slow file exists (the bridge kills it at its limit).
    fault_file = Path(work.name) / "faults"
    fault_reject = Path(work.name) / "fault-reject"
    fault_slow = Path(work.name) / "fault-slow"
    fault_script = Path(work.name) / "fault.py"
    fault_script.write_text("import os, sys, time\n"
                            "log, reject, slow = sys.argv[1:4]\n"
                            "open(log, 'a').write(' '.join(sys.argv[4:]) + '\\n')\n"
                            "if os.path.exists(slow):\n"
                            "    time.sleep(60)\n"
                            "if os.path.exists(reject):\n"
                            "    print('rejected: ' + open(reject).read())\n"
                            "    sys.exit(1)\n"
                            "print('accepted')\n")
    asked = lambda: fault_file.read_text().splitlines() if fault_file.exists() else []
    if LIVE_RECORDING.exists():
        LIVE_RECORDING.unlink()     # the check's own recording of the last run; the bridge never overwrites one
    live_rows = live_incident = None
    bridge = subprocess.Popen([sys.executable, str(ROOT / "host" / "bridge.py"), "--telemetry-port", "0",
                               "--http-port", "0", "--record", str(LIVE_RECORDING), "--launcher-lines", "-",
                               "--restart-command",
                               f"'{sys.executable}' '{script}' '{sent_file}' '{reject_file}'", "--fault-command",
                               f"'{sys.executable}' '{fault_script}' '{fault_file}' '{fault_reject}' '{fault_slow}'"],
                              stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True)
    browser = sender = launcher = None
    try:
        telemetry_port = int(bridge.stdout.readline().rsplit(":", 1)[1])
        page_url = bridge.stdout.readline().split()[1]
        with tempfile.TemporaryDirectory(prefix="dashboard-live-") as profile:
            browser = subprocess.Popen(
                [chrome, "--headless", "--no-sandbox", "--disable-gpu", "--no-first-run",
                 f"--user-data-dir={profile}", f"--window-size={W},{H}", "--force-device-scale-factor=1",
                 "--remote-debugging-port=0", page_url + "&probe=1"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try:
                port_file = Path(profile) / "DevToolsActivePort"
                until = time.monotonic() + 30
                while not port_file.exists() or not port_file.read_text().strip():
                    if time.monotonic() > until:
                        return ["Chromium opened no DevTools port"], ""
                    time.sleep(0.05)
                port = int(port_file.read_text().split()[0])
                cdp = None
                while cdp is None:
                    with urllib.request.urlopen(f"http://127.0.0.1:{port}/json/list", timeout=10) as reply:
                        pages = [t for t in json.load(reply) if t.get("type") == "page"]
                    if pages:
                        cdp = Cdp(pages[0]["webSocketDebuggerUrl"])
                    elif time.monotonic() > until:
                        return ["Chromium shows no page"], ""
                    else:
                        time.sleep(0.05)

                def probe():
                    value = cdp.call("Runtime.evaluate", returnByValue=True,
                                     expression="JSON.stringify(window.probeNow ? window.probeNow() : null)")
                    return json.loads(value["result"].get("value") or "null")

                def wait(step, test):
                    """The first probe that passes `test`, else the last one with a problem noted."""
                    until = time.monotonic() + 10
                    while True:
                        p = probe()
                        if p is not None and test(p):
                            return p
                        if time.monotonic() > until:
                            bad.append(f"{step}: not reached; source bar "
                                       f"{p['status']['source-status']['text']!r}, run line "
                                       f"{p['status']['run-line']['text']!r}, diagnostics {p['diagnostics']!r}"
                                       if p else f"{step}: no probe")
                            return p
                        time.sleep(0.05)

                def shot(name):
                    path = OUT_DIR / name
                    if path.exists():
                        path.unlink()
                    path.write_bytes(base64.b64decode(cdp.call("Page.captureScreenshot", format="png")["data"]))
                    if png_size(path) != (W, H):
                        bad.append(f"screenshot {name} is {png_size(path)}")

                def common(step, p, source, border="hairlineColour"):
                    st = p["status"]
                    same(step, "source bar", st["source-status"]["text"], source)
                    same(step, "mode badge", p["modeBadge"], {"text": NO_MODE, "rendered": True})
                    same(step, "last-confirmed text", st["mode-last"]["text"], "")
                    same(step, "lit chips", [c["text"] for c in p["gestureChips"] if c["lit"]], [])
                    same(step, "caption", (st["gesture-caption"]["text"], st["gesture-caption"]["rendered"]),
                         (NO_PREDICTION, True))
                    same(step, "restart disabled", p["restartDisabled"], True)
                    same(step, "hand border colour", p["handBorderColour"], p[border])
                    same(step, "incident", p["incident"], "No event data received")
                    same(step, "fault reasons", [f["reason"] for f in p["faults"]],
                         [NOT_BUILT if not built else "disconnected" if source == "DISCONNECTED" else
                          "supervisor status not received" for _, built in FAULTS])
                    same(step, "supervisor row", ["Supervisor status", "not received"] in p["diagnostics"], True)
                    same(step, "fixed chips", p["fixedChips"], FIXED_CHIPS)
                    same(step, "force value px", p["forceValuePx"], 40)
                    small = p["smallestText"]
                    if small is None or small["px"] < 18:
                        bad.append(f"{step}: smallest text {small}")
                    if p["scrollWidth"] > W or p["scrollHeight"] > H or (p["innerWidth"], p["innerHeight"]) != (W, H):
                        bad.append(f"{step}: page {p['innerWidth']}x{p['innerHeight']} scrolls "
                                   f"{p['scrollWidth']}x{p['scrollHeight']}")
                    hand = p["regions"]["region-hand"]
                    for name in ("mode-badge", "run-line", "trial", "fail-reason", "restart", "gesture-caption",
                                 "force-value"):
                        if st[name]["rendered"] and not inside(st[name]["box"], hand):
                            bad.append(f"{step}: {name} leaves the hand region")
                        if st[name]["rendered"] and overlap(st[name]["box"], p["handBox"]):
                            bad.append(f"{step}: {name} overlaps the hand")

                feed_row = lambda p: dict(map(tuple, p["diagnostics"])).get("Feed")

                step = "fonts"
                p = wait(step, lambda p: p["fonts"]["settled"])
                if p is None:
                    return bad, ""
                bad += [f"{step}: {text}" for text in font_problems(p)]

                step = "no telemetry"
                p = wait(step, lambda p: feed_row(p) == NO_TELEMETRY)
                if p is None:
                    return bad, ""
                common(step, p, "DISCONNECTED")
                same(step, "force text", (p["forceText"], p["forceUnit"]), ("no data", ""))
                same(step, "run line", p["status"]["run-line"]["text"], "")

                step = "rest pose"
                sender = Sender(telemetry_port)
                sender.start()
                p = wait(step, lambda p: p["status"]["source-status"]["text"] == RECORDED)
                common(step, p, RECORDED, border="mutedColour")
                same(step, "bones", p["bones"], REST_BONES)
                same(step, "run line", p["status"]["run-line"]["text"], "WAITING")
                same(step, "trial", p["status"]["trial"]["text"], "")
                same(step, "force text", (p["forceText"], p["forceUnit"]), ("0", "no limit: run waiting · sensor units"))
                same(step, "feed row", feed_row(p), "simulator telemetry")

                step = "running"
                sender.pose = dict(runId=4, run="Running", gen=9, echo=4, joints=CLOSED, targets=CLOSED,
                                   force=120, limit=300, driven=True)
                p = wait(step, lambda p: p["forceText"] == "120")
                common(step, p, RECORDED)
                same(step, "run line", p["status"]["run-line"]["text"], "RUNNING")
                same(step, "trial", p["status"]["trial"]["text"], "Trial 4")
                same(step, "force unit", p["forceUnit"], "of limit 300 · sensor units")
                want_bones = [h * (1 - 0.6 * j / 900) for h, j in zip(REST_BONES, CLOSED)]
                if any(abs(got - exp) > EPS for got, exp in zip(p["bones"], want_bones)):
                    bad.append(f"{step}: bones {p['bones']!r}, expected {want_bones!r}")
                same(step, "hand dimmed", p["handOpacity"] < 1, False)
                same(step, "count rows", [r for r in p["diagnostics"] if "skipped" in r[0] or "bad" in r[0]], [])
                running_bones = p["bones"]
                shot("state-live.png")

                step = "running, limit 0"
                sender.pose = dict(sender.pose, limit=0)
                p = wait(step, lambda p: p["forceUnit"] != "of limit 300 · sensor units")
                same(step, "force unit", p["forceUnit"], "no limit: hand not driven · sensor units")

                # A failed run as hand-sim reports it: limit 0 by its contract.
                step = "failed"
                sender.pose = dict(sender.pose, run="Failed", force=310, limit=0, skipped=7)
                sender.sock.sendall(b"not a telemetry line\n")
                p = wait(step, lambda p: p["status"]["run-line"]["text"].startswith("FAILED"))
                same(step, "skipped row", ["snapshots skipped by the simulator", "7"] in p["diagnostics"], True)
                same(step, "bad row", ["lines dropped as bad", "1"] in p["diagnostics"], True)
                same(step, "force text", (p["forceText"], p["forceUnit"]), ("310", "no limit: run failed · sensor units"))
                common(step, p, RECORDED, border="mutedColour")
                same(step, "run line", p["status"]["run-line"]["text"], "FAILED: reason not received")
                same(step, "fail reason", (p["status"]["fail-reason"]["text"], p["status"]["fail-reason"]["rendered"]),
                     ("reason not received", True))
                same(step, "restart shown", p["status"]["restart"]["rendered"], True)
                shot("state-live-failed.png")

                step = "sender closed"
                sender.stop()
                sender = None
                p = wait(step, lambda p: p["status"]["source-status"]["text"] == "DISCONNECTED")
                common(step, p, "DISCONNECTED")
                same(step, "bones", p["bones"], running_bones)
                same(step, "force text", p["forceText"], "310")
                same(step, "trial", p["status"]["trial"]["text"], "Trial 4")
                same(step, "feed row", feed_row(p), NO_TELEMETRY)
                same(step, "hand dimmed", p["handOpacity"] < 1, True)
                same(step, "source-disconnected class", "source-disconnected" in p["classes"], True)
                shot("state-live-closed.png")

                # From here on the supervisor's data: status and event lines as launcher -s
                # prints them, written to the bridge's stdin.
                step = "supervisor"
                sender = Sender(telemetry_port)
                sender.pose = dict(runId=4, run="Failed", gen=9, echo=4, joints=CLOSED, targets=CLOSED,
                                   force=310, limit=300, driven=True)
                sender.start()
                launcher = Launcher(bridge.stdin, runId=4, run="Failed", failReason="ForceStale", mode="HOLD_SAFE",
                                    target=2, refused=0, held=0, classifier=1)
                launcher.start()
                # [runId, seq, tick, kind, code, a, b]: run started; EnteredHold, ACTIVE to HOLD_SAFE
                launcher.events([[4, 1, 1000, 2, 0, 12, 0], [4, 2, 1010, 1, 0, 0, 1]])
                first_at = time.monotonic()
                time.sleep(0.9)
                # The second batch arrives 800 ms later than its ticks say, whatever the sleep
                # really took: TargetChanged, then the run fails (ForceStale); 4-9 lost before.
                tick = 1000 + round(((time.monotonic() - first_at) * 1000 - 800) / 10)
                launcher.events([[4, 10, tick, 1, 6, 1, 1], [4, 11, tick + 1, 3, 1, 0, 0]], lost=[4, 4, 4, 9])
                p = wait(step, lambda p: p["modeBadge"]["text"] == "HOLD_SAFE" and
                         any("late" in r["classes"] for r in p["events"]))
                st = p["status"]
                same(step, "source bar", st["source-status"]["text"], RECORDED)
                same(step, "mode badge", p["modeBadge"], {"text": "HOLD_SAFE", "rendered": True})
                same(step, "badge fill, hand border in a failed run", (p["badgeBackground"], p["handBorderColour"]),
                     ("rgba(0, 0, 0, 0)", p["mutedColour"]))
                same(step, "fault reasons", [f["reason"] for f in p["faults"]],
                     [FAILED_WHY if built else NOT_BUILT for _, built in FAULTS])
                same(step, "last-confirmed shown", st["mode-last"]["rendered"], False)
                same(step, "run line", st["run-line"]["text"], "FAILED: " + REASON)
                same(step, "fail reason", (st["fail-reason"]["text"], st["fail-reason"]["rendered"]), (REASON, True))
                same(step, "restart disabled", p["restartDisabled"], False)
                same(step, "trial", st["trial"]["text"], "Trial 4")
                same(step, "lit chips", [c["text"] for c in p["gestureChips"] if c["lit"]], [])
                same(step, "wrist-lit class", "wrist-lit" in p["classes"], False)
                same(step, "caption", (st["gesture-caption"]["text"], st["gesture-caption"]["rendered"]),
                     (NO_PREDICTION, True))
                same(step, "supervisor row", [r for r in p["diagnostics"] if r[0].startswith("Supervisor")],
                     [["Supervisor target", "hand close"]])
                same(step, "count rows", [r for r in p["diagnostics"] if "refused" in r[0] or "held" in r[0]], [])
                same(step, "incident", p["incident"], "Run failed: " + REASON)
                same(step, "lost rows", [r["text"] for r in p["events"] if "lost" in r["classes"]], [LOST])
                late_rows = [r["text"] for r in p["events"] if "late" in r["classes"]]
                same(step, "late rows", late_rows,
                     [f"{tick:,}".replace(",", " ") + "  Target changed" + LATE,
                      f"{tick + 1:,}".replace(",", " ") + "  Run failed · " + REASON + LATE])
                texts = [r["text"] for r in p["events"]]
                order = ["Run started · force 12", "Entered hold · ACTIVE → HOLD_SAFE", LOST, "Target changed",
                         "Run failed"]
                at = [next((i for i, t in enumerate(texts) if part in t), None) for part in order]
                if None in at or at != sorted(at):
                    bad.append(f"{step}: row order {at} for {order!r} in {texts!r}")
                same(step, "on-time rows unmarked", [t for t in texts[:2] if t.endswith("late")], [])
                bad.extend(f"{step}: {problem}" for problem in event_problems(p, {}))
                live_rows, live_incident = texts, p["incident"]
                small = p["smallestText"]
                if small is None or small["px"] < 18:
                    bad.append(f"{step}: smallest text {small}")
                shot("state-live-sup.png")
                # The Tab key itself, from nothing focused: source bar, restart, six faults. Between
                # two rounds headless Chromium rests on the page itself (no element), once.
                walk = []
                cdp.call("Emulation.setFocusEmulationEnabled", enabled=True)
                for _ in range(11):
                    for kind in ("keyDown", "keyUp"):
                        cdp.call("Input.dispatchKeyEvent", type=kind, key="Tab", code="Tab",
                                 windowsVirtualKeyCode=9, nativeVirtualKeyCode=9)
                    at = cdp.call("Runtime.evaluate", returnByValue=True, expression=
                                  "document.activeElement === document.body ? '(page)' : "
                                  "document.activeElement.id || document.activeElement.textContent.slice(0, 20)")
                    walk.append(at["result"].get("value"))
                stops = ["source-status", "restart"] + [label for label, _ in FAULTS]
                same(step, "Tab key order", walk, ((["(page)"] + stops) * 2)[:11])
                cdp.call("Runtime.evaluate", expression="document.activeElement.blur()")
                said = p["a11y"]["live"]["log"]
                same(step, "first announcement", said[:1], ["Source: disconnected. Mode: no data"])
                same(step, "mode and failure announced",
                     [text for text in said if text.endswith("Mode: HOLD_SAFE. Run failed: " + REASON)] != [], True)

                # The restart button on the live feed: one POST to the bridge for the run it was
                # pressed on, none when the stream opens again, a refusal shown in words.
                press = "document.getElementById('restart').click()"
                rows = lambda p: [r["text"] for r in p["events"]]
                refusals = lambda p: [r for r in p["diagnostics"] if r[0].startswith("restart ")]

                step = "restart pressed"
                cdp.call("Runtime.evaluate", expression=press)
                p = wait(step, lambda p: p["status"]["run-line"]["text"].startswith("WAITING") and sent() == 1)
                same(step, "run line", p["status"]["run-line"]["text"], "WAITING: reset not yet confirmed")
                same(step, "restart disabled", p["restartDisabled"], True)
                same(step, "restart-pending class", "restart-pending" in p["classes"], True)
                same(step, "restarts sent", sent(), 1)
                same(step, "refusal rows", refusals(p), [])
                shot("state-live-restart.png")

                step = "stream closed and open again"
                cdp.call("Runtime.evaluate", expression="window.probeReopenStream()")
                p = probe()
                same(step, "source bar when closed", p["status"]["source-status"]["text"], "DISCONNECTED")
                p = wait(step, lambda p: p["status"]["source-status"]["text"] == RECORDED)
                time.sleep(0.5)
                p = probe()
                same(step, "run line", p["status"]["run-line"]["text"], "WAITING: reset not yet confirmed")
                same(step, "restarts sent", sent(), 1)

                step = "next run"
                launcher.status.update(runId=5, run="Running", failReason="None", mode="ACTIVE")
                sender.pose = dict(sender.pose, runId=5, run="Running", force=120)
                p = wait(step, lambda p: p["status"]["run-line"]["text"] == "RUNNING")
                same(step, "restart-pending class", "restart-pending" in p["classes"], False)
                same(step, "trial", p["status"]["trial"]["text"], "Trial 5")
                same(step, "divider row", "Trial 5 started" in rows(p), True)
                same(step, "restarts sent", sent(), 1)

                # The fault keys on the live feed: one POST to the bridge per key, with the frame's
                # run id and, for a classifier fault, the number of the status line; the answer in
                # the button's state line; none when the stream opens again.
                def key(digit):
                    for kind in ("keyDown", "keyUp"):
                        cdp.call("Input.dispatchKeyEvent", type=kind, key=str(digit), code=f"Digit{digit}",
                                 windowsVirtualKeyCode=48 + digit, nativeVirtualKeyCode=48 + digit)

                states = lambda p: [f["state"] for f in p["faults"]]
                reasons = lambda p: [f["reason"] for f in p["faults"]]
                free = [None if built else NOT_BUILT for _, built in FAULTS]

                step = "faults may be pressed"
                p = wait(step, lambda p: reasons(p) == free)
                same(step, "state lines", states(p), [""] * 6)
                same(step, "badge filled", p["badgeBackground"] not in ("rgba(0, 0, 0, 0)", p["hairlineColour"]), True)
                same(step, "hand border colour", p["handBorderColour"], p["badgeBackground"])
                same(step, "force unit", p["forceUnit"], "of limit 300 · sensor units")
                same(step, "commands run", asked(), [])
                incident = p["incident"]

                step = "key 4"
                key(4)
                p = wait(step, lambda p: states(p)[3] == "acknowledged")
                same(step, "state lines", states(p), ["", "", "", "acknowledged", "", ""])
                same(step, "commands run", asked(), ["noise 5"])
                same(step, "request", p["faultRequest"], {"path": "/fault/noise", "body": {"runId": 5}})
                same(step, "may be pressed again", reasons(p), free)
                same(step, "incident", p["incident"], incident)
                shot("state-live-fault-acknowledged.png")

                step = "key 1"
                key(1)
                p = wait(step, lambda p: states(p)[0] == "acknowledged")
                same(step, "commands run", asked(), ["noise 5", "kill-classifier 5 1"])
                same(step, "request", p["faultRequest"],
                     {"path": "/fault/kill-classifier", "body": {"runId": 5, "classifier": 1}})

                step = "key 3"
                key(3)
                p = wait(step, lambda p: states(p)[2] == "acknowledged")
                same(step, "commands run", asked(), ["noise 5", "kill-classifier 5 1", "flood 5"])
                same(step, "request", p["faultRequest"], {"path": "/fault/flood", "body": {"runId": 5}})
                same(step, "may be pressed again", reasons(p), free)

                step = "key 5, rejected by the launcher"
                fault_reject.write_text("sensor fault active")
                key(5)
                p = wait(step, lambda p: states(p)[4] != "" and states(p)[4] != "requested")
                same(step, "state lines", states(p), ["acknowledged", "", "acknowledged", "acknowledged", REJECTED, ""])
                same(step, "commands run", len(asked()), 4)
                same(step, "may be pressed again", reasons(p), free)
                fault_reject.unlink()

                step = "key 4 in a text field"
                cdp.call("Runtime.evaluate", expression="{ const i = document.createElement('input'); "
                         "i.id = 'probe-input'; document.body.append(i); i.focus(); }")
                key(4)
                time.sleep(0.3)
                p = probe()
                same(step, "commands run", len(asked()), 4)
                same(step, "requests built", p["faultRequests"], 4)
                cdp.call("Runtime.evaluate", expression="document.getElementById('probe-input').remove()")

                step = "key 4, no answer"
                fault_slow.write_text("")
                key(4)
                pressed = time.monotonic()
                p = wait(step + " (requested)", lambda p: states(p)[3] == "requested")
                same(step, "reasons while it waits", reasons(p), [BUSY if built else NOT_BUILT for _, built in FAULTS])
                key(5)      # a second request while one is open: not made
                shot("state-live-fault-requested.png")
                cdp.call("Runtime.evaluate", expression="window.probeReopenStream()")
                p = wait(step + " (stream open again)", lambda p: p["status"]["source-status"]["text"] == RECORDED)
                same(step, "still requested", states(p)[3], "requested")
                p = wait(step, lambda p: states(p)[3] == "no answer")
                same(step, "ended at the bridge's limit", 4.5 <= time.monotonic() - pressed <= 7.5, True)
                fault_slow.unlink()
                time.sleep(0.5)
                p = probe()
                same(step, "state lines", states(p), ["acknowledged", "", "acknowledged", "no answer", REJECTED, ""])
                same(step, "commands run", asked(), ["noise 5", "kill-classifier 5 1", "flood 5", "flatline 5", "noise 5"])
                same(step, "may be pressed again", reasons(p), free)
                same(step, "smallest text", p["smallestText"]["px"] >= 18, True)
                bad.extend(f"{step}: {problem}" for problem in fault_problems(
                    p, dict(states={1: "acknowledged", 3: "acknowledged", 4: "no answer", 5: REJECTED}, requests=5,
                            request={"path": "/fault/noise", "body": {"runId": 5}})))
                said = p["a11y"]["live"]["log"]
                for sentence in ("Add sensor noise: requested", "Add sensor noise: acknowledged",
                                 "Kill classifier: acknowledged", "Flood CPU: acknowledged",
                                 "Flatline sensor: rejected, sensor fault active",
                                 "Add sensor noise: no answer"):
                    same(step, f"announced {sentence!r}", any(sentence in text for text in said), True)
                shot("state-live-fault-no-answer.png")

                # The page still shows run 5 failed while the bridge already has it Running: the
                # page's thread is kept busy for 400 ms, the status changes after 100 ms, and the
                # press comes before the page takes the new frame.
                step = "press refused"
                launcher.status.update(run="Failed", failReason="ForceStale", mode="HOLD_SAFE")
                p = wait(step + " (failed again)", lambda p: p["restartDisabled"] is False)

                def now_running():
                    launcher.status.update(run="Running", failReason="None", mode="ACTIVE")
                    launcher.write(launcher_line("@status", **launcher.status))

                timer = threading.Timer(0.1, now_running)
                timer.start()
                cdp.call("Runtime.evaluate", expression="{ const t = performance.now(); "
                         "while (performance.now() - t < 400); " + press + "; }")
                timer.join()
                p = wait(step, lambda p: refusals(p) != [])
                same(step, "refusal row", refusals(p), [["restart not sent", "run 5 is not failed"]])
                same(step, "restart-pending class", "restart-pending" in p["classes"], False)
                same(step, "restarts sent", sent(), 1)
                shot("state-live-restart-refused.png")
                launcher.status.update(run="Failed", failReason="ForceStale", mode="HOLD_SAFE")
                p = wait(step + " (failed, row kept)", lambda p: p["restartDisabled"] is False)
                same(step, "refusal row kept on the same run", len(refusals(p)), 1)

                # The launcher rejects: its reason is shown as the launcher's, and the run may be
                # asked for again.
                step = "restart rejected by the launcher"
                reject_file.write_text("no fresh status")
                cdp.call("Runtime.evaluate", expression=press)
                p = wait(step, lambda p: refusals(p) == [["restart rejected", "no fresh status"]])
                same(step, "restart-pending class", "restart-pending" in p["classes"], False)
                same(step, "restart disabled", p["restartDisabled"], False)
                same(step, "restarts sent", sent(), 1)
                reject_file.unlink()

                # A restart that is sent and brings no new run: WAITING ends after RESTART_WAIT_MS on
                # the page's clock, in words; nothing is sent again, and a second press for that
                # run is refused by the bridge.
                step = "restart sent, no new run"
                cdp.call("Runtime.evaluate", expression=press)
                pressed = time.monotonic()
                p = wait(step + " (waiting)", lambda p: "restart-pending" in p["classes"] and sent() == 2)
                same(step, "run line", p["status"]["run-line"]["text"], "WAITING: reset not yet confirmed")
                same(step, "no row while waiting", refusals(p), [])
                time.sleep(max(0, pressed + 4.0 - time.monotonic()))
                p = probe()
                same(step, "still waiting after 4 s", "restart-pending" in p["classes"], True)
                p = wait(step, lambda p: refusals(p) != [])
                same(step, "ended at 6 s", 5.5 <= time.monotonic() - pressed <= 7.5, True)
                same(step, "row", refusals(p), [["restart sent", "no new run after 6 s"]])
                same(step, "restart-pending class", "restart-pending" in p["classes"], False)
                same(step, "run line", p["status"]["run-line"]["text"].startswith("FAILED: "), True)
                same(step, "restart disabled", p["restartDisabled"], False)
                time.sleep(1.0)
                same(step, "restarts sent", sent(), 2)
                shot("state-live-restart-no-new-run.png")
                cdp.call("Runtime.evaluate", expression=press)
                p = wait(step + " (second press)",
                         lambda p: refusals(p) == [["restart not sent", "restart already sent for run 5"]])
                same(step, "restarts sent after a second press", sent(), 2)

                step = "supervisor status stale"
                launcher.stop()         # no more status lines; telemetry goes on
                launcher = None
                p = wait(step, lambda p: "sup-stale" in p["classes"])
                st = p["status"]
                same(step, "source bar", st["source-status"]["text"], RECORDED)
                same(step, "badge shown", p["modeBadge"]["rendered"], False)
                same(step, "last confirmed", (st["mode-last"]["text"], st["mode-last"]["rendered"]),
                     ("Last confirmed: HOLD_SAFE, 1 s ago", True))
                same(step, "fail reason not current", st["fail-reason"]["text"].startswith("last confirmed 1 s ago: "),
                     True)
                same(step, "restart disabled", p["restartDisabled"], True)
                same(step, "hand dimmed", p["handOpacity"] < 1, False)
                same(step, "lost rows kept", [r["text"] for r in p["events"] if "lost" in r["classes"]], [LOST])
                shot("state-live-sup-stale.png")
                said = p["a11y"]["live"]["log"]
                same(step, "one live region", p["a11y"]["live"]["regions"], ["#live-region"])
                same(step, "trial 5 announced", [text for text in said if "Trial 5 started" in text] != [], True)
                same(step, "pending announced", PENDING_SAID in said, True)
                same(step, "ages, forces or rows announced", [text for text in said if re.search(r"\d s\b|\d{3}", text)], [])
                if len(said) > 45:
                    bad.append(f"{step}: {len(said)} announcements in one short session: {said[-6:]!r}")
                sender.stop()
                sender = None
            finally:
                browser.kill()
                browser.wait()
        # The bridge is stopped as a user stops it; its recording must end with its end line.
        bridge.terminate()
        bridge.wait(timeout=15)
        if live_rows is not None:
            bad += recording_problems(chrome, LIVE_RECORDING, live_rows, live_incident)
    except (OSError, ValueError, IndexError, KeyError, TypeError) as error:
        bad.append(f"{type(error).__name__}: {error}")
    finally:
        if sender is not None:
            sender.done.set()
        if launcher is not None:
            launcher.done.set()
        bridge.kill()
        bridge.wait()
        work.cleanup()
    shown = (f"{len(FONT_FACES)} faces loaded through the bridge, both families drawn | {RECORDED} | {NO_MODE} | RUNNING | Trial 4 | force 120 of limit 300 | bones shortened | "
             f"FAILED: reason not received | then DISCONNECTED, bones kept | launcher lines: HOLD_SAFE | "
             f"FAILED: {REASON}, badge without fill | {LOST} | rows{LATE} | no chip lit | Tab key: source bar, restart, six faults by label | announced without ages | restart pressed: 1 sent, WAITING, none "
             f"on reopen | Trial 5 started | key 4: noise 5 acknowledged | key 1: kill-classifier 5 1 | key 3: flood 5 | key 5: {REJECTED} | "
             f"key 4 in a text field: nothing | key 4: no answer at the bridge's limit, none on reopen | failed, limit 0: "
             f"no limit: run failed | refused: run 5 is not failed | rejected by the launcher: no fresh status | "
             f"restart sent · no new run after 6 s, 2 sent, second press refused | then status stale, last confirmed")
    return bad, shown


def main():
    chrome = find_chrome()
    if not chrome:
        print("dashboard  FAIL: no Chromium found (set CHROME, or install a Playwright Chromium build)")
        return 1
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    url = PAGE.as_uri() + "?probe=1"

    with tempfile.TemporaryDirectory(prefix="dashboard-check-") as profile:
        dom = run_chrome(chrome, profile, "--dump-dom", url)
        if SHOT.exists():
            SHOT.unlink()   # a stale screenshot must not pass for a new one
        shot = run_chrome(chrome, profile, f"--screenshot={SHOT}", PAGE.as_uri())

        rows = []
        for row, _name, switches, _want in ROWS:
            row_url = PAGE.as_uri() + "?" + switches
            row_dom = run_chrome(chrome, profile, "--dump-dom", row_url + "&probe=1")
            row_shot = OUT_DIR / f"state-{row}.png"
            if row_shot.exists():
                row_shot.unlink()
            run_chrome(chrome, profile, f"--screenshot={row_shot}", row_url)
            rows.append((read_probe(row_dom), row_shot))
        fault_rows = []
        for row, _name, switches, _want in FAULT_ROWS:
            row_url = PAGE.as_uri() + "?" + switches
            row_dom = run_chrome(chrome, profile, "--dump-dom", row_url + "&probe=1")
            row_shot = OUT_DIR / f"state-{row}.png"
            if row_shot.exists():
                row_shot.unlink()
            run_chrome(chrome, profile, f"--screenshot={row_shot}", row_url)
            fault_rows.append((read_probe(row_dom), row_shot))

        calm = read_probe(run_chrome(chrome, profile, "--force-prefers-reduced-motion", "--dump-dom",
                                     PAGE.as_uri() + "?" + REDUCED_MOTION + "&probe=1"))
        calm_rows = [read_probe(run_chrome(chrome, profile, "--force-prefers-reduced-motion", "--dump-dom",
                                           PAGE.as_uri() + "?" + switches + "&probe=1")) for switches in CALM_ROWS]
        said_runs = [read_probe(run_chrome(chrome, profile, "--dump-dom", PAGE.as_uri() + "?" + switches + "&probe=1"))
                     for _name, switches, _want in SAID_RUNS]
        hairline = read_probe(run_chrome(chrome, profile, "--dump-dom", PAGE.as_uri() + "?" + HAIRLINE[0] + "&probe=1"))
        narrow = []
        for name, switches, _want in NARROW_ROWS:
            row_url = PAGE.as_uri() + "?" + switches
            narrow_probe = read_probe(run_chrome(chrome, profile, "--dump-dom", row_url + "&probe=1",
                                                 size=(NARROW_W, NARROW_H)))
            narrow_shot = OUT_DIR / f"narrow-{name}.png"
            if narrow_shot.exists():
                narrow_shot.unlink()
            tall = max(NARROW_H, int(narrow_probe["scrollHeight"])) if narrow_probe else NARROW_H
            run_chrome(chrome, profile, f"--screenshot={narrow_shot}", row_url, size=(NARROW_W, tall))
            narrow.append((narrow_probe, narrow_shot, tall))
        wide = read_probe(run_chrome(chrome, profile, "--dump-dom", PAGE.as_uri() + "?" + ROWS[0][2] + "&probe=1",
                                     size=(WIDE_W, NARROW_H)))

    probe = read_probe(dom)
    if probe is None:
        print(f"dashboard  FAIL: no probe output from {chrome} (exit {dom.returncode})")
        print(dom.stderr[-2000:])
        return 1

    failed = 0

    def check(name, ok, detail):
        nonlocal failed
        failed += 0 if ok else 1
        print(f"{'ok  ' if ok else 'FAIL'}  {name}: {detail}")

    check("viewport", probe["innerWidth"] == W and probe["innerHeight"] == H,
          f'{probe["innerWidth"]}x{probe["innerHeight"]}')
    check("no scroll", probe["scrollWidth"] <= W and probe["scrollHeight"] <= H,
          f'scroll {probe["scrollWidth"]}x{probe["scrollHeight"]}')

    regions = probe["regions"]
    missing = [r for r in REGIONS if not regions.get(r)]
    check("regions exist", not missing, "all five" if not missing else "missing " + ", ".join(missing))
    present = {r: regions[r] for r in REGIONS if regions.get(r)}
    empty = [r for r, b in present.items() if b["w"] <= 0 or b["h"] <= 0]
    check("regions have area", not empty and not missing, "all" if not empty else "empty " + ", ".join(empty))
    outside = [r for r, b in present.items()
               if b["x"] < -EPS or b["y"] < -EPS or b["x"] + b["w"] > W + EPS or b["y"] + b["h"] > H + EPS]
    check("regions inside frame", not outside and not missing,
          "all" if not outside else "outside " + ", ".join(outside))
    names = list(present)
    clashes = [f"{a}/{b}" for i, a in enumerate(names) for b in names[i + 1:]
               if overlap(present[a], present[b])]
    check("regions do not overlap", not clashes and not missing,
          "none" if not clashes else ", ".join(clashes))

    if "region-hand" in present:
        share = present["region-hand"]["w"] / W
        check("hand width", 0.53 <= share <= 0.57, f"{share:.1%} of the frame (53%-57%)")
    else:
        check("hand width", False, "region-hand missing")

    small = probe["smallestText"]
    check("smallest text", small is not None and small["px"] >= 18,
          f'{small["px"]:g} px at {small["element"]}' if small else "no text found")
    check("mode badge", probe["modeBadgePx"] == 44, f'{probe["modeBadgePx"]:g} px (44)')
    check("force value", probe["forceValuePx"] == 40, f'{probe["forceValuePx"]:g} px (40)')

    font_bad = font_problems(probe)
    drawn = probe["fonts"]["drawn"]
    check("fonts", not font_bad,
          f'{len(probe["fonts"]["faces"])} faces loaded from host/fonts/; ' + "; ".join(
              f'{family} drawn (sample {m["width"]:g} px, fallback {m["fallbackWidth"]:g} px)'
              for family, m in drawn.items()) if not font_bad else "; ".join(font_bad))

    size = png_size(SHOT) if SHOT.exists() else None
    check("screenshot", size == (W, H),
          f"{size[0]}x{size[1]} at {SHOT.relative_to(ROOT)}" if size
          else f"not written (exit {shot.returncode})")

    lowest, tab_orders, rows_ok = {}, {}, failed
    for (row, name, switches, want), (row_probe, row_shot) in zip(ROWS, rows):
        if row_probe is None:
            check(f"row {row} {name}", False, f"no probe output for ?{switches}")
            continue
        bad = (font_problems(row_probe) + row_problems(row_probe, want) + identity_problems(row_probe, want) +
               event_problems(row_probe, want) + a11y_problems(row_probe, want))
        contrast_bad, row_lowest = contrast_problems(row_probe)
        bad += contrast_bad
        for kind, (ratio, element) in row_lowest.items():
            if kind not in lowest or ratio < lowest[kind][0]:
                lowest[kind] = (ratio, element, row)
        if tuple(expected_stops(want)) not in tab_orders:
            tab_orders[tuple(expected_stops(want))] = row
        if not row_shot.exists() or png_size(row_shot) != (W, H):
            bad.append(f"screenshot {row_shot.name} not written")
        shown = want["source"] + " | " + want.get("badge", want.get("last", "")) + " | " + want["run"]
        if "incident" in want:
            shown += " | " + want["incident"]
        for key in ("lost", "denied"):
            if key in want:
                shown += " | " + want[key]
        if want.get("late"):
            shown += " | " + "; ".join(want["late"])
        if want.get("replay"):
            shown += " | watermark | 0 fault buttons"
        if want["lit"] is not None:
            shown += f' | chip "{GESTURES[want["lit"]]}" lit'
        if want["lit"] == 5:
            shown += f' | caption "{CAPTION}"'
        if want.get("cue"):
            shown += " | mode cue"
        check(f"row {row} {name}", not bad, shown if not bad else "; ".join(bad))

    by_row = {row: row_probe for (row, _n, _s, _w), (row_probe, _shot) in zip(ROWS, rows)}
    for (row, name, switches, want), (row_probe, row_shot) in zip(FAULT_ROWS, fault_rows):
        base = by_row.get(want["like"]) if "like" in want else None
        if row_probe is None or ("like" in want and base is None):
            check(f"row {row} {name}", False, f"no probe output for ?{switches}")
            continue
        contrast_bad, _ = contrast_problems(row_probe)
        bad = font_problems(row_probe) + fault_problems(row_probe, want, base) + contrast_bad
        if not row_shot.exists() or png_size(row_shot) != (W, H):
            bad.append(f"screenshot {row_shot.name} not written")
        if want.get("replay"):
            shown = "0 fault buttons"
        else:
            lines = [f'{label}: {f["state"]}' for (label, _), f in zip(FAULTS, row_probe["faults"]) if f["state"]]
            shown = "; ".join(lines) if lines else "six empty state lines"
            if want.get("why"):
                shown += f' | may not be pressed: {want["why"]}'
        shown += f' | {want.get("requests", 0)} request(s)'
        if want.get("request"):
            shown += f' {want["request"]["path"]} {json.dumps(want["request"]["body"])}'
        check(f"row {row} {name}", not bad, shown if not bad else "; ".join(bad))

    if calm is None:
        check("reduced motion", False, f"no probe output for ?{REDUCED_MOTION}")
    else:
        got = (calm["badgeTransition"], calm["handRegionTransition"], "mode-cue" in calm["classes"])
        check("reduced motion", got == ("0s", "0s", True) and not font_problems(calm),
              "; ".join(font_problems(calm)) or f"badge transition {got[0]}, hand region {got[1]}, outline {'kept' if got[2] else 'missing'}")

    rows_ok = failed == rows_ok
    check("contrast", rows_ok and len(lowest) == 2, "lowest over all rows: " + "; ".join(
        f"{kind} text {ratio:.2f}:1 at {element} in row {row} ({LARGE_RATIO if kind == 'large' else BODY_RATIO:g}:1)"
        for kind, (ratio, element, row) in sorted(lowest.items())) if rows_ok else "see the rows above")
    if hairline is None:
        check("contrast check fails when it must", False, f"no probe output for ?{HAIRLINE[0]}")
    else:
        hairline_bad, _ = contrast_problems(hairline)
        check("contrast check fails when it must",
              len(hairline_bad) == 1 and hairline_bad[0].startswith(f"contrast {HAIRLINE[1]} "),
              f"?{HAIRLINE[0]} reports: " + ("; ".join(hairline_bad) or "nothing"))
    short = lambda stop: stop.split('"')[1] if '"' in stop else stop
    check("tab order", rows_ok, "; ".join(
        f"row {row}: " + " → ".join(short(stop) for stop in stops) for stops, row in tab_orders.items())
        + "; ring 2 px solid, 3:1 or more, not clipped" if rows_ok else "see the rows above")

    for (name, switches, want), said_probe in zip(SAID_RUNS, said_runs):
        got = said_probe["a11y"]["live"]["log"] if said_probe else None
        check(f"announced, {name}", got == want,
              " | ".join(got) if got == want else f"?{switches}: {got!r}, expected {want!r}")

    moving = [None if calm_probe is None else calm_probe["a11y"]["moving"] for calm_probe in calm_rows]
    check("reduced motion, every element", all(m == [] for m in moving),
          f"reduced motion: 0 elements with a duration (?{', ?'.join(CALM_ROWS)})" if all(m == [] for m in moving)
          else f"with a duration: {moving!r}")

    for (name, switches, want), (narrow_probe, narrow_shot, tall) in zip(NARROW_ROWS, narrow):
        if narrow_probe is None:
            check(f"{NARROW_W} px {name}", False, f"no probe output for ?{switches}")
            continue
        contrast_bad, _ = contrast_problems(narrow_probe)
        bad = (font_problems(narrow_probe) + stack_problems(narrow_probe, want) +
               a11y_problems(narrow_probe, want, wide=False) + contrast_bad)
        if not narrow_shot.exists() or png_size(narrow_shot) != (NARROW_W, tall):
            bad.append(f"screenshot {narrow_shot.name} not written")
        boxes = {b["id"]: b for b in narrow_probe["a11y"]["stack"]}
        order = " → ".join(f"{group} ({', '.join(n for n in ids if boxes[n]['rendered'])})" for group, ids in STACK_GROUPS)
        small = narrow_probe["smallestText"]
        check(f"{NARROW_W} px {name}", not bad,
              f"{order}; {narrow_probe['scrollWidth']} px wide in {narrow_probe['a11y']['clientWidth']} px, no sideways "
              f"scroll; {narrow_probe['scrollHeight']} px tall; smallest text {small['px']:g} px; "
              f"{narrow_shot.relative_to(ROOT)}" if not bad else "; ".join(bad))

    base = rows[0][0]
    if wide is None or base is None:
        check(f"{WIDE_W} px unchanged", False, "no probe output")
    else:
        moved = [key for key in ("frame", "regions", "status") if wide[key] != base[key]]
        moved += ["stack"] if wide["a11y"]["stack"] != base["a11y"]["stack"] else []
        check(f"{WIDE_W} px unchanged", not moved and wide["innerWidth"] == WIDE_W,
              f"at {wide['innerWidth']} px wide the frame is {wide['frame']['w']:g}x{wide['frame']['h']:g} and every "
              f"box is where it is at {W} px" if not moved else "differs from the 1920 px row in " + ", ".join(moved))

    live_bad, live_shown = live_problems(chrome)
    check("row live bridge feed", not live_bad, live_shown if not live_bad else "; ".join(live_bad))

    print("dashboard  PASS" if failed == 0 else f"dashboard  FAIL ({failed} check(s))")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
