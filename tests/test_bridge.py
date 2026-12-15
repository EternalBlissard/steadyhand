"""host/bridge.py: line checks, frame building, the launcher's status and event lines, the event
store and lateness as plain functions and on a Feed with a test clock; then the bridge as a
process on free ports with a telemetry sender, launcher lines on its stdin and page clients
over real sockets."""
import http.client
import io
import json
import re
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


@pytest.mark.parametrize("run", [[], ["Running"], {}, {"Running": 1}, [["Running"]]])
def test_a_run_that_is_a_list_or_object_is_a_bad_line_and_the_next_good_line_is_taken(run):
    assert bridge.parse_line(line(1, run=run), None) is None
    feed = bridge.Feed("RecordedEmg")
    assert feed.take(line(1)) is True
    assert feed.take(line(2, run=run)) is False
    assert (feed.bad, feed.version, feed.frame()["sim"]["seq"]) == (1, 1, 1)
    assert feed.take(line(3, run="Failed")) is True
    assert (feed.bad, feed.frame()["sim"]["seq"], feed.frame()["sim"]["run"]) == (1, 3, "Failed")


STATUS_LINE = {"v": 1, "ms": 5, "tickMs": 10, "source": "Fixture", "runId": 1, "run": "Running",
               "failReason": "None", "mode": "ACTIVE", "target": 0, "refused": 0, "held": 0, "classifier": 1}
EVENTS_LINE = {"v": 1, "ms": 5, "runId": 1, "run": "Running", "more": False, "lost": None, "next": [1, 1],
               "e": [[1, 1, 5, 1, 0, 0, 1]]}
ODD_VALUES = ([], ["Running"], {}, {"Running": 1}, [[1]], "x", 1.5, None, True, -1, 2 ** 70)


def test_no_value_of_any_field_makes_a_line_check_raise():
    """Every field of the three line kinds, with values of every JSON type: accepted or dropped
    with a reason, never an exception (which would end the thread that reads the input)."""
    good_line = json.loads(line(1))
    for check, good in ((lambda text: bridge.check_line(text, None), good_line),
                        (bridge.check_status, STATUS_LINE), (bridge.check_events, EVENTS_LINE)):
        assert check(json.dumps(good))[1] is None
        for key in good:
            for value in ODD_VALUES:
                parsed, reason = check(json.dumps({**good, key: value}))
                assert (parsed is None) == isinstance(reason, str)
    for position in range(7):
        for value in ODD_VALUES:
            row = list(EVENTS_LINE["e"][0])
            row[position] = value
            parsed, reason = bridge.check_events(json.dumps({**EVENTS_LINE, "e": [row]}))
            assert (parsed is None) == isinstance(reason, str)


DEEP_LINES = {"list20000": "[" * 20000 + "]" * 20000,
              "object20000": '{"a":' * 20000 + "1" + "}" * 20000,
              "list100000": "[" * 100000 + "]" * 100000,
              "object100000": '{"a":' * 100000 + "1" + "}" * 100000}


@pytest.mark.parametrize("deep", DEEP_LINES.values(), ids=DEEP_LINES.keys())
def test_a_line_nested_too_deep_is_not_json_in_every_line_kind(deep):
    for check in (lambda text: bridge.check_line(text, None), bridge.check_status, bridge.check_events):
        assert check(deep) == (None, "not JSON")


@pytest.mark.parametrize("deep", DEEP_LINES.values(), ids=DEEP_LINES.keys())
def test_a_deep_launcher_line_is_one_dropped_line_and_the_feed_goes_on(deep):
    out = io.StringIO()
    feed = bridge.Feed("RecordedEmg", report_to=out)
    assert feed.take_launcher("@status " + json.dumps(STATUS_LINE)) is True
    assert feed.take_launcher("@status " + deep) is False
    assert feed.take_launcher("@events " + deep) is False
    assert feed.bad == 2 and out.getvalue().count("\n") == 2 and out.getvalue().count("not JSON") == 2
    assert f"(cut, {len(deep) + 8} chars)" in out.getvalue() and len(out.getvalue()) < 900
    assert feed.take_launcher("@status " + json.dumps(STATUS_LINE)) is True and feed.bad == 2


@pytest.mark.parametrize("deep", DEEP_LINES.values(), ids=DEEP_LINES.keys())
def test_a_deep_telemetry_line_over_the_limit_is_dropped_unparsed(deep):
    out = io.StringIO()
    feed = bridge.Feed("RecordedEmg", report_to=out)
    assert feed.take(deep) is False and feed.bad == 1
    assert f"{len(deep)} chars in a complete line, limit 4096" in out.getvalue()
    assert feed.take(line(1)) is True


def test_a_deep_line_in_a_recording_is_skipped_not_raised(tmp_path):
    deep = DEEP_LINES["list20000"]
    assert bridge.check_record(deep) == (None, "not JSON")
    path = tmp_path / "rec.jsonl"
    path.write_text(deep + "\n")
    assert bridge.load_recording(str(path))[3] is not None


def serve_telemetry(feed):
    server = socket.socket()
    server.bind(("127.0.0.1", 0))
    server.listen(1)

    def run():
        try:
            bridge.telemetry_loop(server, feed)
        except OSError:      # the test closed the listening socket
            pass
    threading.Thread(target=run, daemon=True).start()
    return server, socket.create_connection(server.getsockname())


def wait_for(condition):
    end = time.monotonic() + 5
    while not condition() and time.monotonic() < end:
        time.sleep(0.01)
    return condition()


def test_the_telemetry_reader_thread_lives_on_after_a_deep_line():
    feed = bridge.Feed("RecordedEmg", report_to=io.StringIO())
    server, client = serve_telemetry(feed)
    with client, server:
        client.sendall(line(1).encode() + b"\n" + ("[" * 3000 + "]" * 3000).encode() + b"\n")
        client.sendall(("[" * 30000 + "]" * 30000).encode() + b"\n" + line(2).encode() + b"\n")
        assert wait_for(lambda: feed.bad >= 2 and feed.version == 2)   # a long line split over recvs may count more
        assert feed.frame()["sim"]["seq"] == 2


def test_the_launcher_reader_thread_lives_on_after_a_deep_line():
    feed = bridge.Feed("RecordedEmg", report_to=io.StringIO())
    deep = DEEP_LINES["list20000"]
    stream = io.BytesIO(("@status " + deep + "\n@events " + deep + "\n@status "
                         + json.dumps(STATUS_LINE) + "\n").encode())
    bridge.launcher_loop(stream, feed, io.BytesIO())
    assert feed.bad == 2 and feed.status is not None


def padded(length):
    text = line(1)
    return text[:-1] + ',"pad":"' + "x" * (length - len(text) - 9) + '"}'


def test_a_complete_telemetry_line_has_the_length_limit_of_an_unfinished_one():
    # a longer line is dropped unparsed; one of the limit is judged as today (here: extra key)
    assert len(padded(4096)) == 4096 and len(padded(4097)) == 4097
    out = io.StringIO()
    feed = bridge.Feed("RecordedEmg", report_to=out)
    assert feed.take(line(1)) is True
    assert feed.take(padded(4096)) is False
    assert "keys differ" in out.getvalue()
    assert feed.take(padded(4097)) is False
    assert "4097 chars in a complete line, limit 4096" in out.getvalue()
    assert "(cut, 4097 chars)" in out.getvalue()
    assert feed.bad == 2 and feed.take(line(2)) is True


def test_a_whole_over_long_line_in_one_recv_is_dropped_with_its_length():
    out = io.StringIO()
    feed = bridge.Feed("RecordedEmg", report_to=out)
    server, client = serve_telemetry(feed)
    with client, server:
        client.sendall(padded(4097).encode() + b"\n" + line(2).encode() + b"\n")
        assert wait_for(lambda: feed.version == 1)
        assert feed.bad == 1 and "4097 chars" in out.getvalue() and "limit 4096" in out.getvalue()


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


# The launcher's lines (launcher/status_lines.h).

def status(**over):
    fields = {"v": 1, "ms": 1000, "tickMs": 10, "source": "RecordedEmg", "runId": 7, "run": "Running",
              "failReason": "None", "mode": "ACTIVE", "target": 2, "refused": 0, "held": 0, "classifier": 1}
    fields.update(over)
    return "@status " + json.dumps(fields, separators=(",", ":"))


def events(rows, lost=None, **over):
    fields = {"v": 1, "ms": 1000, "runId": 7, "run": "Running", "more": False, "lost": lost,
              "next": [7, 1], "e": rows}
    fields.update(over)
    return "@events " + json.dumps(fields, separators=(",", ":"))


def step(seq, tick, run_id=7):
    """A TargetChanged step entry, ACTIVE before and after."""
    return [run_id, seq, tick, 1, 6, 0, 0]


def at(seq, run_id=7):
    return {"runId": run_id, "seq": seq}


def messages(data):
    """Stream bytes as a list of ("frame" | "events" | "comment", value)."""
    out = []
    for block in data.decode().split("\n\n"):
        if block.startswith("event: events\ndata: "):
            out.append(("events", json.loads(block.split("data: ", 1)[1])))
        elif block.startswith("data: "):
            out.append(("frame", json.loads(block[6:])))
        elif block:
            out.append(("comment", block))
    return out


def owed(feed, client, clock=time.monotonic):
    """What Feed.wait() gives `client` now. Only for a client that is owed something."""
    return messages(feed.wait(client, clock))


def page_client(feed):
    """A new page client that has been told there is no telemetry connection."""
    client = feed.client()
    assert owed(feed, client) == [("frame", {"v": 1, "connected": False})]
    return client


def seqs(batch):
    return [e["at"]["seq"] for e in batch["events"]]


class Clock:
    def __init__(self, now=100.0):
        self.now = now

    def __call__(self):
        return self.now


def test_status_line_is_checked_field_by_field():
    good = bridge.parse_status(status()[8:])
    assert good["mode"] == "ACTIVE" and good["tickMs"] == 10
    whole = json.loads(status()[8:])
    for bad in (status(v=2), status(mode="Active"), status(mode="?"), status(run="Waiting"),
                status(failReason="Stale"), status(source="Camera"), status(target=-1), status(tickMs=0),
                status(held=True), status(classifier=-1), status(classifier="1"), status(classifier=None),
                "@status {not json", "@status [1]",
                "@status " + json.dumps({k: v for k, v in whole.items() if k != "classifier"}),
                "@status " + json.dumps({**whole, "extra": 1}),
                "@status " + json.dumps({k: v for k, v in whole.items() if k != "held"})):
        assert bridge.parse_status(bad[8:]) is None, bad


def test_events_line_gets_the_pages_names():
    text = events([[7, 1, 17150, 2, 0, 12, 0], [7, 2, 17190, 1, 3, 2, 3], [7, 3, 17204, 1, 65535, 3, 0],
                   [7, 4, 17300, 3, 1, 0, 0], [7, 5, 17400, 4, 2, 8, 0], [7, 6, 17500, 5, 0x5301, 4242, 0],
                   [7, 7, 17600, 1, 99, 9, 0], [7, 8, 17700, 77, 5, 6, 7]], lost=[6, 40, 6, 45])
    batch = bridge.parse_events(text[8:])
    assert batch["lost"] == {"first": {"runId": 6, "seq": 40}, "last": {"runId": 6, "seq": 45}}
    assert batch["events"] == [
        {"at": at(1), "tick": 17150, "kind": "RunStarted", "code": 0, "a": 12, "b": 0},
        {"at": at(2), "tick": 17190, "kind": "Step", "code": "RecoveryStarted", "a": "RelaxSafe", "b": "Recovering"},
        {"at": at(3), "tick": 17204, "kind": "Step", "code": "None", "a": "Recovering", "b": "Active"},
        {"at": at(4), "tick": 17300, "kind": "RunFailed", "code": "ForceStale", "a": 0, "b": 0},
        {"at": at(5), "tick": 17400, "kind": "RestartRequested", "code": "Failed", "a": 8, "b": 0},
        {"at": at(6), "tick": 17500, "kind": "Refused", "code": "kCommand", "a": 4242, "b": 0},
        {"at": at(7), "tick": 17600, "kind": "Step", "code": 99, "a": 9, "b": "Active"},   # no name: the number
        {"at": at(8), "tick": 17700, "kind": 77, "code": 5, "a": 6, "b": 7},
    ]
    assert bridge.parse_events(events([])[8:]) == {"lost": None, "events": []}
    for bad in (events([[7, 1, 2, 1, 6, 0]]), events([step(i, i) for i in range(1, 18)]), events([], lost=[1, 2, 3]),
                events([], more=1), events([], next=[7]), events([], v=2), events([[7, 1, 2, 1, 6, 0, -1]]),
                events([], run="?"), "@events {", "@events " + json.dumps({"v": 1})):
        assert bridge.parse_events(bad[8:]) is None, bad


def test_lateness_is_measured_against_the_smallest_delay_of_the_window():
    history = bridge.collections.deque()
    assert bridge.late_ms(history, 10_000, 5_000) is None           # the first batch is the baseline
    assert bridge.late_ms(history, 11_000, 5_800) == 800
    assert bridge.late_ms(history, 12_000, 5_500) is None           # 500 is not above the limit
    assert bridge.late_ms(history, 13_000, 5_501) == 501
    assert bridge.late_ms(history, 14_000, 4_000) is None           # a smaller delay is the new baseline
    assert bridge.late_ms(history, 15_000, 5_000) == 1000
    # After 60 s the old baselines have left the window: clocks that drifted apart by 5 s make
    # no batch late by themselves.
    assert bridge.late_ms(history, 80_000, 9_000) is None
    assert bridge.late_ms(history, 80_100, 9_000) is None
    assert [arrival for arrival, _ in history] == [80_000, 80_100]


def test_no_status_line_yet_gives_sup_null_and_a_status_line_fills_it_with_its_age():
    clock = Clock()
    feed = bridge.Feed("Fixture")
    assert feed.take(line(1))
    assert feed.frame(clock)["sup"] is None and feed.frame(clock)["source"] == "Fixture"
    assert feed.take_launcher(status(run="Failed", failReason="ForceStale", mode="HOLD_SAFE", target=3,
                                     refused=2, held=5), clock)
    clock.now += 0.120
    frame = feed.frame(clock)
    assert frame["sup"] == {"runId": 7, "run": "Failed", "failReason": "ForceStale", "mode": "HOLD_SAFE",
                            "target": 3, "refused": 2, "held": 5, "classifier": 1, "ageMs": 120}
    assert frame["source"] == "RecordedEmg"                         # the launcher's, once it sent one
    assert list(frame) == ["v", "connected", "replay", "source", "sim", "sup", "skipped", "bad"]
    clock.now += 3.0                                                # the input ended: sup stays and ages
    assert feed.frame(clock)["sup"]["ageMs"] == 3120


def test_a_status_line_makes_a_frame_due_but_a_frame_still_needs_a_telemetry_line(monkeypatch):
    monkeypatch.setattr(bridge, "IDLE_S", 0.01)
    monkeypatch.setattr(bridge, "FRAME_MIN_S", 0.0)
    feed = bridge.Feed("RecordedEmg")
    feed.opened()
    client = feed.client()
    assert feed.take_launcher(status())
    assert owed(feed, client) == [("comment", ": idle")]             # no telemetry line yet: no frame
    assert feed.take(line(1))
    (kind, frame), = owed(feed, client)
    assert kind == "frame" and frame["sup"]["mode"] == "ACTIVE" and frame["sim"]["seq"] == 1
    assert owed(feed, client) == [("comment", ": idle")]
    assert feed.take_launcher(status(mode="HOLD_SAFE"))
    (kind, frame), = owed(feed, client)                              # due without a new telemetry line
    assert kind == "frame" and frame["sup"]["mode"] == "HOLD_SAFE" and frame["sim"]["seq"] == 1
    feed.closed()
    feed.opened()                                                    # a new hand-sim
    assert owed(feed, client) == [("frame", {"v": 1, "connected": False})]
    assert feed.take_launcher(status(mode="RELAX_SAFE"))
    assert owed(feed, client) == [("comment", ": idle")]             # its first line has not come
    assert feed.take(line(1))
    assert owed(feed, client)[0][1]["sup"]["mode"] == "RELAX_SAFE"


@pytest.mark.parametrize("text", [
    "@status {not json", "@events {not json", "@status", "@other {}", "@", status(mode="?"),
    events([[1, 2, 3]]), status().replace("@status ", "@status"),
])
def test_bad_launcher_line_is_counted_and_changes_nothing(text):
    feed = bridge.Feed("RecordedEmg")
    assert feed.take(line(1))
    assert feed.take_launcher(text) is False
    assert (feed.bad, feed.total, feed.frame()["sup"], feed.frame()["bad"]) == (1, 0, None, 1)


def test_batch_with_a_lost_range_reaches_the_page_client_with_that_range():
    feed = bridge.Feed("RecordedEmg")
    client = page_client(feed)
    assert feed.take_launcher(events([step(10, 500), step(11, 510)], lost=[7, 4, 7, 9]))
    assert owed(feed, client) == [("events", {
        "lost": {"first": at(4), "last": at(9)},
        "events": [{"at": at(10), "tick": 500, "kind": "Step", "code": "TargetChanged", "a": "Active", "b": "Active"},
                   {"at": at(11), "tick": 510, "kind": "Step", "code": "TargetChanged", "a": "Active", "b": "Active"}],
    })]
    assert feed.take_launcher(events([], lost=[7, 12, 8, 3]))        # a lost range and no entry
    assert owed(feed, client) == [("events", {"lost": {"first": at(12), "last": at(3, 8)}, "events": []})]
    # a jump in seq without a lost range is passed on as it is: no range is made up
    assert feed.take_launcher(events([step(4, 600, 8), step(9, 610, 8)]))
    (kind, batch), = owed(feed, client)
    assert kind == "events" and "lost" not in batch and seqs(batch) == [4, 9]


def test_of_two_batches_the_one_arriving_800_ms_after_its_ticks_say_is_late():
    clock = Clock()
    feed = bridge.Feed("RecordedEmg")
    client = page_client(feed)
    assert feed.take_launcher(events([step(1, 1000)]), clock)        # before any status line: no tickMs,
    (_, batch), = owed(feed, client, clock)                          # so nothing is measured
    assert "lateMs" not in batch
    assert feed.take_launcher(status(), clock)                       # tickMs 10
    assert feed.take_launcher(events([step(2, 2000), step(3, 2001)]), clock)
    clock.now += 1.8                                                 # 100 ticks = 1000 ms later by the ticks
    assert feed.take_launcher(events([step(4, 2100), step(5, 2150)]), clock)
    clock.now += 0.5
    assert feed.take_launcher(events([step(6, 2230)]), clock)        # 2300 ms by the ticks in 2.3 s: on time
    clock.now += 0.5
    assert feed.take_launcher(events([step(7, 2250)]), clock)        # 300 ms behind: under the limit
    got = owed(feed, client, clock)
    assert all(kind == "events" for kind, _ in got)
    assert [(seqs(b), b.get("lateMs", "none")) for _, b in got] == [([2, 3], "none"), ([4, 5], 800), ([6, 7], "none")]


def test_new_client_gets_the_held_entries_in_order_with_the_lateness_of_their_arrival():
    clock = Clock()
    feed = bridge.Feed("RecordedEmg")
    assert feed.take_launcher(status(), clock)
    assert feed.take_launcher(events([step(1, 100), step(2, 110)]), clock)
    clock.now += 1.0
    assert feed.take_launcher(events([step(3, 120)], lost=[6, 1, 6, 2]), clock)   # 200 ms by ticks: 800 late
    assert feed.take_launcher(events([step(1, 200, 8)]), clock)
    clock.now += 50.0                                                # the page connects much later
    client = page_client(feed)
    got = owed(feed, client, clock)
    assert [(b.get("lost"), b.get("lateMs"), [(e["at"]["runId"], e["at"]["seq"]) for e in b["events"]])
            for _, b in got] == [
        (None, None, [(7, 1), (7, 2)]),
        ({"first": at(1, 6), "last": at(2, 6)}, None, []),
        (None, 800, [(7, 3)]),
        (None, None, [(8, 1)]),      # same arrival, a later tick: the new baseline, not late
    ]
    assert all(kind == "events" for kind, _ in got)
    assert client.pos == feed.total == 5 and len(got) == 4


def test_store_overflow_gives_a_client_that_fell_behind_one_lost_batch_for_what_it_missed(monkeypatch):
    monkeypatch.setattr(bridge, "EVENT_STORE", 8)
    feed = bridge.Feed("RecordedEmg")
    behind = page_client(feed)
    reader = page_client(feed)
    for first in (1, 5):
        assert feed.take_launcher(events([step(first + i, 100 + first + i) for i in range(4)]))
    assert [seqs(b) for _, b in owed(feed, reader)] == [[1, 2, 3, 4, 5, 6, 7, 8]]
    assert feed.take_launcher(events([step(9 + i, 200 + i) for i in range(3)]))    # 1, 2, 3 leave the store
    assert owed(feed, reader) == [("events", {"events": [e for e in owed_entries(feed, 9, 11)]})]
    got = owed(feed, behind)
    assert got[0] == ("events", {"lost": {"first": at(1), "last": at(3)}, "events": [e for e in owed_entries(feed, 4, 11)]})
    assert len(got) == 1                                             # one lost batch, then the rest in order
    late = page_client(feed)                                             # a new client: nothing counts as lost
    (_, batch), = owed(feed, late)
    assert "lost" not in batch and seqs(batch) == [4, 5, 6, 7, 8, 9, 10, 11]
    feed.gone(behind)
    assert behind not in feed.clients and reader in feed.clients


def owed_entries(feed, first, last):
    return [item["e"] for item in feed.store if "e" in item and first <= item["e"]["at"]["seq"] <= last]


def test_a_dropped_lost_range_is_part_of_what_a_client_missed(monkeypatch):
    monkeypatch.setattr(bridge, "EVENT_STORE", 4)
    feed = bridge.Feed("RecordedEmg")
    behind = page_client(feed)
    assert feed.take_launcher(events([step(5, 100)], lost=[7, 2, 7, 4]))
    assert feed.take_launcher(events([step(6 + i, 110 + i) for i in range(4)]))   # the range and entry 5 leave
    (_, batch), = owed(feed, behind)
    assert batch["lost"] == {"first": at(2), "last": at(5)} and seqs(batch) == [6, 7, 8, 9]


def test_a_long_backlog_goes_out_in_pieces_and_stays_in_order(monkeypatch):
    monkeypatch.setattr(bridge, "EVENTS_PER_WAIT", 5)
    feed = bridge.Feed("RecordedEmg")
    for first in range(1, 13, 4):
        assert feed.take_launcher(events([step(first + i, first + i) for i in range(4)]))
    client = page_client(feed)
    got = []
    while client.pos < feed.total:
        (_, batch), = owed(feed, client)
        assert len(batch["events"]) <= 5
        got += seqs(batch)
    assert got == list(range(1, 13))


# The bridge as a process.

# What is dropped is reported, the first few times.

def reporting():
    out = io.StringIO()
    return bridge.Feed("RecordedEmg", report_to=out), out


def quoted(text):
    """A dropped line as its report shows it."""
    cut = f" (cut, {len(text)} chars)" if len(text) > bridge.REPORT_CHARS else ""
    return ascii(text[:bridge.REPORT_CHARS]) + cut


def without(text, key):
    return json.dumps({k: v for k, v in json.loads(text).items() if k != key}, separators=(",", ":"))


@pytest.mark.parametrize("text, reason", [
    ("{not json", "not JSON"),
    ("", "not JSON"),
    ("[1,2,3]", "not a JSON object"),
    (without(line(1), "limit"), "keys differ: missing 'limit'"),
    (line(1, extra=0, more=1), "keys differ: extra 'extra', 'more'"),
    (without(line(1, extra=0), "gen"), "keys differ: missing 'gen'; extra 'extra'"),
    (line(1, v=2), '"v" is 2, not 1'),
    (line(1, force=-1), '"force" is not a count: -1'),
    (line(1, tNs=1.5), '"tNs" is not a count: 1.5'),
    (line(1, run="Stopped"), '"run" is not one of Waiting, Running, Failed: "Stopped"'),
    (line(1, run=["Running"]), '"run" is not one of Waiting, Running, Failed: ["Running"]'),
    (line(1, run=[]), '"run" is not one of Waiting, Running, Failed: []'),
    (line(1, run={"Running": 1}), '"run" is not one of Waiting, Running, Failed: {"Running":1}'),
    (line(1, run={}), '"run" is not one of Waiting, Running, Failed: {}'),
    (line(1, joints=[0, 0, 0, 0]), '"joints" is not five counts: [0,0,0,0]'),
    (line(1, targets="x"), '"targets" is not five counts: "x"'),
    (line(1, driven=1), '"driven" is not true or false: 1'),
    (line(1, object="x"), '"object" is not a count or null: "x"'),
])
def test_a_dropped_telemetry_line_is_reported_once_with_what_failed(text, reason):
    feed, out = reporting()
    assert feed.take(text) is False
    assert out.getvalue() == f"bridge: dropped telemetry line (bad 1): {reason}: {quoted(text)}\n"
    assert bridge.check_line(text, None) == (None, reason)


def test_a_seq_drop_is_reported_with_both_numbers_and_an_accepted_line_with_nothing():
    feed, out = reporting()
    assert feed.take(line(41)) and feed.take_launcher(status()) and feed.take_launcher(events([step(1, 5)]))
    assert out.getvalue() == ""
    assert not feed.take(line(41, force=2))
    assert not feed.take(line(7))
    assert feed.take(line(42))
    assert out.getvalue().splitlines() == [
        f"bridge: dropped telemetry line (bad 1): seq 41 not above 41: {quoted(line(41, force=2))}",
        f"bridge: dropped telemetry line (bad 2): seq 7 not above 41: {quoted(line(7))}",
    ]
    assert feed.frame()["bad"] == 2
    assert bridge.check_line(line(42), 41) == (json.loads(line(42)), None)


@pytest.mark.parametrize("text, reason", [
    ("@status {not json", "@status: not JSON"),
    ("@status [1]", "@status: not a JSON object"),
    (status(v=2), '@status: "v" is 2, not 1'),
    (status(target=-1), '@status: "target" is not a count: -1'),
    (status(tickMs=0), '@status: "tickMs" is 0'),
    (status(mode="?"), '@status: "mode" is not one of ACTIVE, HOLD_SAFE, RELAX_SAFE, RECOVERING: "?"'),
    (status(source="Camera"), '@status: "source" is not one of RecordedEmg, Fixture: "Camera"'),
    ("@status " + without(status(hold=1)[8:], "held"), "@status: keys differ: missing 'held'; extra 'hold'"),
    ("@events {", "@events: not JSON"),
    ('@events {"v":1}', "@events: keys differ: missing 'e', 'lost', 'more', 'ms', 'next', 'run', 'runId'"),
    (events([], run="?"), '@events: "run" is not one of WaitingForForce, Running, Failed: "?"'),
    (events([], more=1), '@events: "more" is not true or false: 1'),
    (events([], next=[7]), '@events: "next" is not two counts: [7]'),
    (events([], lost=[1, 2, 3]), '@events: "lost" is not four counts or null: [1,2,3]'),
    (events(7), '@events: "e" is not a list: 7'),
    (events([step(1, 5), [1, 2, 3]]), '@events: "e" entry 1 is not seven counts: [1,2,3]'),
    (events([step(i, i) for i in range(1, 18)]), '@events: "e" has 17 entries, more than 16'),
    ("@other {}", 'starts with neither "@status " nor "@events "'),
    ("@", 'starts with neither "@status " nor "@events "'),
    (status().replace("@status ", "@status"), 'starts with neither "@status " nor "@events "'),
])
def test_a_dropped_launcher_line_is_reported_with_its_kind_and_what_failed(text, reason):
    feed, out = reporting()
    assert feed.take_launcher(text) is False
    assert out.getvalue() == f"bridge: dropped launcher line (bad 1): {reason}: {quoted(text)}\n"


def test_a_long_unfinished_line_is_reported_with_its_length_and_its_start():
    feed, out = reporting()
    feed.reject(5000, "abc" * 50)
    assert out.getvalue() == ("bridge: dropped unfinished telemetry line (bad 1): 5000 bytes without a line end, "
                              f"limit 4096: {ascii('abc' * 50)} (cut, 5000 bytes)\n")
    assert feed.bad == 1


def test_a_flood_gives_eight_reports_and_one_closing_line_and_is_still_counted():
    feed, out = reporting()
    assert (bridge.REPORT_LIMIT, bridge.REPORT_CHARS) == (8, 200)   # the values the owner was asked about
    for i in range(20):
        assert not feed.take(f"x{i}")
    for i in range(20):
        assert not feed.take_launcher(f"@x{i}")
    for i in range(10):
        feed.reject(5000, "y")
    reports = out.getvalue().splitlines()
    assert len(reports) == 9 and out.getvalue().endswith("\n")
    assert reports[:8] == [f"bridge: dropped telemetry line (bad {i + 1}): not JSON: 'x{i}'" for i in range(8)]
    assert reports[8] == ("bridge: more lines dropped (bad 9); the first 8 are reported above, "
                          "further drops are only counted")
    assert feed.bad == 50
    assert feed.take(line(1)) and feed.frame()["bad"] == 50


def test_exactly_eight_drops_give_no_closing_line():
    feed, out = reporting()
    for i in range(8):
        assert not feed.take_launcher("@nothing")
    assert len(out.getvalue().splitlines()) == 8 and "more lines" not in out.getvalue()


def test_a_long_dropped_line_is_cut_and_its_length_stated():
    feed, out = reporting()
    assert not feed.take("z" * 4000)    # under LINE_LIMIT; a longer one is dropped for its length
    assert out.getvalue() == f"bridge: dropped telemetry line (bad 1): not JSON: '{'z' * 200}' (cut, 4000 chars)\n"
    assert not feed.take("z" * 200)                                 # at the limit: whole, no length
    assert out.getvalue().splitlines()[1] == f"bridge: dropped telemetry line (bad 2): not JSON: '{'z' * 200}'"
    wide = line(1, **{"k" * 3000: 0, "j\x1b" * 500: 0})             # the reason is bounded too
    assert not feed.take(wide)
    report = out.getvalue().splitlines()[2]
    assert len(report) < 700 and "\x1b" not in report and report.endswith(f"(cut, {len(wide)} chars)")


def test_control_bytes_of_a_dropped_line_do_not_reach_the_terminal():
    feed, out = reporting()
    assert not feed.take("\x1b[2Jone\ntwo\r\x07\x00 caf\u00e9 \ufffd")
    assert not feed.take_launcher("@\x1b[2J\nthree")
    feed.reject(4097, "\x1b[2J\nfour")
    text = out.getvalue()
    assert text.count("\n") == 3 and text.endswith("\n") and text.isascii()
    assert all(char == "\n" or char.isprintable() for char in text)
    assert "'\\x1b[2Jone\\ntwo\\r\\x07\\x00 caf\\xe9 \\ufffd'" in text.splitlines()[0]


def test_a_stream_that_cannot_be_written_to_stops_no_reader():
    out = io.StringIO()
    out.close()
    feed = bridge.Feed("RecordedEmg", report_to=out)
    assert not feed.take("x") and not feed.take_launcher("@x")
    assert feed.take(line(1)) and feed.frame()["bad"] == 2


class Page:
    """A page client: GET /stream on a raw socket, items collected by a thread."""

    def __init__(self, port, read=True):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sock.sendall(b"GET /stream HTTP/1.1\r\nHost: test\r\nAccept: text/event-stream\r\n\r\n")
        self.items = []     # (arrival time, frame dict) or (arrival time, comment text)
        self.events = []    # batches of "event: events" messages, in order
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
                    if text.startswith("event: events\ndata: "):
                        self.events.append(json.loads(text.split("data: ", 1)[1]))
                        continue
                    self.items.append((now, json.loads(text[6:]) if text.startswith("data: ") else text))

    def frames(self):
        with self.lock:
            return [item for _, item in self.items if isinstance(item, dict)]

    def batches(self):
        with self.lock:
            return list(self.events)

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


def start(*more, **pipes):
    return subprocess.Popen([sys.executable, str(ROOT / "host" / "bridge.py"), "--telemetry-port", "0",
                             "--http-port", "0", *more], stdout=subprocess.PIPE, text=True, **pipes)


@pytest.fixture
def running(request):
    """The bridge as a process. With the parameter "lines": started with --launcher-lines -,
    the launcher's part played on proc.stdin, the bridge's stderr on proc.stderr."""
    if getattr(request, "param", None) == "lines":
        proc = start("--launcher-lines", "-", stdin=subprocess.PIPE, stderr=subprocess.PIPE)
    else:
        proc = start()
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
    try:
        got = first.recv(16)
    except ConnectionResetError:    # closed while a line of ours was still unread: also nothing sent
        got = b""
    assert got == b""               # closed by the bridge, nothing sent first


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


def test_nothing_but_the_page_the_stream_and_the_fonts_is_served(running):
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
    assert error.value.code == 404


FONT_NAMES = ["IBMPlexSans-Regular.woff2", "IBMPlexSans-Medium.woff2", "IBMPlexSans-SemiBold.woff2",
              "IBMPlexSans-Bold.woff2", "IBMPlexMono-Regular.woff2", "IBMPlexMono-SemiBold.woff2"]


def test_the_font_table_is_the_files_the_page_names_and_the_files_in_the_directory():
    page = (ROOT / "host" / "dashboard.html").read_text()
    named = re.findall(r'url\("fonts/([^"]+)"\)', page)
    assert sorted(named) == sorted(FONT_NAMES) and len(set(named)) == len(named)
    rules = re.findall(r"@font-face\s*\{[^}]*\}", page)
    assert len(rules) == len(FONT_NAMES) and not any("local(" in rule for rule in rules)
    assert sorted(bridge.FONTS) == sorted(FONT_NAMES)
    for name, path in bridge.FONTS.items():
        assert path == ROOT / "host" / "fonts" / name
    held = sorted(p.name for p in (ROOT / "host" / "fonts").iterdir())
    assert held == sorted(FONT_NAMES + ["OFL.txt"])
    licence = (ROOT / "host" / "fonts" / "OFL.txt").read_text(encoding="utf-8")
    assert "SIL OPEN FONT LICENSE Version 1.1" in licence
    assert 'IBM Corp. with Reserved Font Name "Plex"' in licence


@pytest.mark.parametrize("name", FONT_NAMES)
def test_a_listed_font_is_served_as_its_bytes(running, name):
    want = (ROOT / "host" / "fonts" / name).read_bytes()
    assert want[:4] == b"wOF2"
    for suffix in ("", "?v=1"):
        with urllib.request.urlopen(f"http://127.0.0.1:{running.http_port}/fonts/{name}{suffix}",
                                    timeout=5) as reply:
            assert reply.status == 200
            assert reply.headers["Content-Type"] == "font/woff2"
            assert reply.headers["Content-Length"] == str(len(want))
            assert reply.read() == want


@pytest.mark.parametrize("path", [
    "/fonts", "/fonts/", "/fonts/x.woff2", "/fonts/OFL.txt", "/fonts/../bridge.py",
    "/fonts/%2e%2e/bridge.py", "/fonts/..%2fbridge.py", "/fonts/../fonts/IBMPlexSans-Regular.woff2",
    "/fonts/./IBMPlexSans-Regular.woff2", "/fonts//IBMPlexSans-Regular.woff2",
    "/fonts/IBMPlexSans-Regular.woff2/", "/fonts/ibmplexsans-regular.woff2",
    "/fonts/IBMPlexSans-Regular.woff2%00", "/fonts//etc/passwd", "/fonts/%2fetc%2fpasswd",
    "//etc/passwd", "/host/fonts/IBMPlexSans-Regular.woff2", "/IBMPlexSans-Regular.woff2",
    "/fonts/" + str(ROOT / "host" / "fonts" / "IBMPlexSans-Regular.woff2"),
])
def test_no_other_name_under_fonts_is_served(running, path):
    # http.client sends the path as written (urllib would not normalise it either).
    conn = http.client.HTTPConnection("127.0.0.1", running.http_port, timeout=5)
    try:
        conn.request("GET", path)
        reply = conn.getresponse()
        reply.read()
        assert reply.status == 404
    finally:
        conn.close()


def test_a_font_is_served_to_get_only(running):
    for method in ("POST", "PUT", "DELETE", "HEAD"):
        conn = http.client.HTTPConnection("127.0.0.1", running.http_port, timeout=5)
        try:
            conn.request(method, "/fonts/IBMPlexSans-Regular.woff2", body=b"x" if method != "HEAD" else None)
            reply = conn.getresponse()
            body = reply.read()
            assert reply.status in (404, 501) and not body.startswith(b"wOF2")
        finally:
            conn.close()


def say(running, *lines):
    """The launcher's part: whole lines on the bridge's stdin."""
    running.proc.stdin.write("".join(text + "\n" for text in lines))
    running.proc.stdin.flush()


def fresh(running, **over):
    """The launcher says one status line, and this returns once the bridge has taken it: a page
    client has been sent a frame that carries it. The line is told apart by its count of refused
    commands, a new number at each call. A request that needs a fresh status follows this call
    directly, with no file written and no command run in between: the status may be 1000 ms old
    at most, and that time is not the test's to spend on the disk."""
    if not hasattr(running, "watch"):       # frames carry a status only once a telemetry line was taken
        sender = running.sender()
        time.sleep(0.1)                     # the bridge has taken the telemetry connection
        running.watch, running.said = running.page(), 0
        assert running.watch.wait_for(lambda: running.watch.head is not None)
        send(sender, line(1))
        assert running.watch.wait_for(lambda: len(running.watch.frames()) > 0)
    running.said += 1
    said = running.said
    say(running, status(refused=said, **over))
    assert running.watch.wait_for(lambda: any((frame.get("sup") or {}).get("refused") == said
                                              for frame in running.watch.frames()))


lines_only = pytest.mark.parametrize("running", ["lines"], indirect=True)


@lines_only
def test_launcher_lines_on_stdin_fill_sup_and_reach_the_page_as_events(running):
    sender = running.sender()
    time.sleep(0.1)
    page = running.page()
    assert page.wait_for(lambda: page.head is not None)
    send(sender, line(1))
    assert page.wait_for(lambda: len(page.frames()) == 1)
    assert page.frames()[0]["sup"] is None                          # no status line yet

    say(running, "launcher       12 ms  supervisor name open",
        status(run="Failed", failReason="ForceStale", mode="HOLD_SAFE", target=2),
        "@status {broken", "hand-sim: a line of its own",
        events([step(10, 500)], lost=[7, 4, 7, 9]))
    assert page.wait_for(lambda: page.frames()[-1]["sup"] is not None)   # due without a new telemetry line
    frame = page.frames()[-1]
    sup = frame["sup"]
    assert 0 <= sup.pop("ageMs") < 1000
    assert sup == {"runId": 7, "run": "Failed", "failReason": "ForceStale", "mode": "HOLD_SAFE", "target": 2,
                   "refused": 0, "held": 0, "classifier": 1}
    assert frame["sim"]["seq"] == 1 and frame["bad"] == 1           # the broken "@" line, nothing else
    assert page.wait_for(lambda: len(page.batches()) == 1)
    assert page.batches()[0]["lost"] == {"first": at(4), "last": at(9)}
    assert seqs(page.batches()[0]) == [10] and "lateMs" not in page.batches()[0]

    # Lateness on real clocks: the second batch's ticks say 200 ms later, it comes 1 s later.
    say(running, events([step(11, 1000)]))
    time.sleep(1.0)
    say(running, events([step(12, 1020)]))
    assert page.wait_for(lambda: len(page.batches()) == 3)
    assert "lateMs" not in page.batches()[1]
    assert 700 <= page.batches()[2]["lateMs"] <= 950
    assert [seqs(b) for b in page.batches()] == [[10], [11], [12]]

    late = running.page()                                           # a new page client gets what is held
    assert late.wait_for(lambda: sum(len(b["events"]) for b in late.batches()) == 3)
    assert [seq for b in late.batches() for seq in seqs(b)] == [10, 11, 12]
    assert late.batches()[0]["lost"] == {"first": at(4), "last": at(9)}
    assert late.batches()[-1]["lateMs"] == page.batches()[2]["lateMs"]   # as measured at its arrival

    running.proc.stdin.close()                                      # the launcher is gone: sup stays and ages
    time.sleep(0.6)
    send(sender, line(3))
    assert page.wait_for(lambda: page.frames()[-1]["sim"]["seq"] == 3)
    assert page.frames()[-1]["sup"]["mode"] == "HOLD_SAFE" and page.frames()[-1]["sup"]["ageMs"] >= 1500
    running.proc.kill()
    other = running.proc.stderr.read()
    assert other == ("launcher       12 ms  supervisor name open\n"
                     "bridge: dropped launcher line (bad 1): @status: not JSON: '@status {broken'\n"
                     "hand-sim: a line of its own\n")


@lines_only
def test_dropped_lines_of_both_inputs_are_reported_on_the_bridges_stderr(running):
    page = running.page()
    sender = running.sender()
    time.sleep(0.1)
    send(sender, "garbage", line(1))
    assert page.wait_for(lambda: any(f.get("bad") == 1 for f in page.frames()))
    say(running, "@other {}", status())
    assert page.wait_for(lambda: page.frames()[-1].get("sup") is not None)
    assert page.frames()[-1]["bad"] == 2                            # the count on the page is the same count
    sender.sendall(b"x" * (bridge.LINE_LIMIT + 1))                  # no line end: thrown away as it stands
    time.sleep(0.3)
    send(sender, "", line(2))                                       # its line end comes late: an empty line
    assert page.wait_for(lambda: page.frames()[-1]["sim"]["seq"] == 2)
    assert page.frames()[-1]["bad"] == 4
    running.proc.kill()
    assert running.proc.stderr.read().splitlines() == [
        "bridge: dropped telemetry line (bad 1): not JSON: 'garbage'",
        "bridge: dropped launcher line (bad 2): starts with neither \"@status \" nor \"@events \": '@other {}'",
        "bridge: dropped unfinished telemetry line (bad 3): 4097 bytes without a line end, limit 4096: "
        + ascii("x" * 200) + " (cut, 4097 bytes)",
        "bridge: dropped telemetry line (bad 4): not JSON: ''",
    ]


@lines_only
def test_a_run_that_is_a_list_or_object_does_not_end_the_telemetry_reader(running):
    page = running.page()
    sender = running.sender()
    time.sleep(0.1)
    send(sender, line(1), line(2, run=["Running"]), line(3, run={"Running": 1}), line(4))
    assert page.wait_for(lambda: any(f.get("sim", {}).get("seq") == 4 for f in page.frames()))
    assert page.frames()[-1]["bad"] == 2
    running.proc.kill()
    assert running.proc.stderr.read().splitlines() == [
        "bridge: dropped telemetry line (bad 1): \"run\" is not one of Waiting, Running, Failed: [\"Running\"]: "
        + ascii(line(2, run=["Running"])),
        "bridge: dropped telemetry line (bad 2): \"run\" is not one of Waiting, Running, Failed: {\"Running\":1}: "
        + ascii(line(3, run={"Running": 1})),
    ]


@lines_only
def test_events_reach_the_page_without_a_telemetry_connection(running):
    page = running.page()
    assert page.wait_for(lambda: page.frames() == [{"v": 1, "connected": False}])
    say(running, status(), events([step(1, 100), step(2, 101)]))
    assert page.wait_for(lambda: len(page.batches()) == 1)
    assert seqs(page.batches()[0]) == [1, 2]
    time.sleep(0.2)
    assert page.frames() == [{"v": 1, "connected": False}]          # a frame still needs the simulator



# Restart: POST /restart.

FAILED = dict(runId=7, run="Failed", failReason="ForceStale", mode="HOLD_SAFE")


def test_own_origin_is_the_address_the_request_was_sent_to_on_this_machine():
    own = bridge.own_origin
    assert own(None, "127.0.0.1:8600") and own(None, None)             # no Origin: not a cross-site request
    assert own("http://127.0.0.1:8600", "127.0.0.1:8600")
    assert own("http://127.0.0.1:8601", "127.0.0.1:8601")              # reached through a forwarded port
    assert own("http://localhost:8601", "localhost:8601")
    assert not own("http://127.0.0.1:8601", "127.0.0.1:8600")          # a page of another local server
    assert not own("http://localhost:8600", "127.0.0.1:8600")
    assert not own("http://evil.example", "127.0.0.1:8600")
    assert not own("http://evil.example:8600", "evil.example:8600")    # a foreign name pointed at this machine
    assert not own("https://127.0.0.1:8600", "127.0.0.1:8600")
    assert not own("http://127.0.0.1", "127.0.0.1")                    # no port
    assert not own("http://127.0.0.1:x", "127.0.0.1:x")
    assert not own("http://127.0.0.1:8600", None)
    assert not own("null", "127.0.0.1:8600")


def test_restart_verdict_names_the_first_rule_that_fails():
    sup = bridge.parse_status(status(**FAILED)[8:])
    verdict = bridge.restart_verdict
    assert verdict(sup, 0, True, 7, set()) is None
    assert verdict(sup, bridge.RESTART_STATUS_MAX_AGE_MS, True, 7, set()) is None
    assert verdict(sup, 0, False, 7, set()) == "launcher output ended"
    assert verdict(None, 0, True, 7, set()) == "no fresh supervisor status"
    assert verdict(sup, bridge.RESTART_STATUS_MAX_AGE_MS + 1, True, 7, set()) == "no fresh supervisor status"
    assert verdict(sup, 0, True, 6, set()) == "run 6 is not the current run"
    assert verdict(sup, 0, True, 8, {8}) == "run 8 is not the current run"
    running_now = bridge.parse_status(status(run="Running")[8:])
    assert verdict(running_now, 0, True, 7, set()) == "run 7 is not failed"
    assert verdict(running_now, 0, True, 6, set()) == "run 6 is not the current run"
    assert verdict(sup, 0, True, 7, {7}) == "restart already sent for run 7"
    assert verdict(sup, 0, True, 7, {6}) is None


def test_feed_restart_runs_the_command_once_per_run_id_and_forgets_a_failed_one():
    clock = Clock()
    ran = []
    ends = [(0, "accepted")]

    def run(words):
        ran.append(words)
        return ends[0]

    assert bridge.Feed("RecordedEmg").restart(7, run, clock) == (409, "no control route")
    feed = bridge.Feed("RecordedEmg", ["cmd", "restart"])
    assert feed.restart(7, run, clock) == (409, "launcher output ended")
    feed.launcher(True)
    assert feed.restart(7, run, clock) == (409, "no fresh supervisor status")
    assert feed.take_launcher(status(**FAILED), clock)
    clock.now += 1.2
    assert feed.restart(7, run, clock) == (409, "no fresh supervisor status")      # stale
    assert feed.take_launcher(status(**FAILED), clock)
    assert ran == []

    for ends[0] in ((3, "no launcher: No such file or directory"), (None, "time limit"), (255, ""),
                    (0, ""), (1, "accepted"), (0, "rejected: run not failed")):
        assert feed.restart(7, run, clock) == (502, "restart command failed")
    ends[0] = (1, "rejected: run not failed")
    assert feed.restart(7, run, clock) == (200, "run not failed")                  # the launcher's words
    ends[0] = (0, "accepted")
    assert feed.restart(7, run, clock) == (202, "")                                # the same id passes now
    assert feed.restart(7, run, clock) == (409, "restart already sent for run 7")
    assert ran == [["cmd", "restart", "7"]] * 8    # the run id as one word the bridge wrote

    assert feed.take_launcher(status(runId=8), clock)                              # the new run, Running
    assert feed.restart(7, run, clock) == (409, "run 7 is not the current run")
    assert feed.restart(8, run, clock) == (409, "run 8 is not failed")
    feed.launcher(False)
    assert feed.restart(8, run, clock) == (409, "launcher output ended")
    assert len(ran) == 8


def test_two_requests_at_once_run_the_command_once():
    feed = bridge.Feed("RecordedEmg", ["cmd"])
    feed.launcher(True)
    assert feed.take_launcher(status(**FAILED))
    ran = []
    inside = threading.Event()
    go = threading.Event()

    def slow(words):
        ran.append(words)
        inside.set()
        go.wait(5)
        return 0, "accepted"

    answers = []
    first = threading.Thread(target=lambda: answers.append(feed.restart(7, slow)))
    first.start()
    assert inside.wait(5)
    assert feed.restart(7, slow) == (409, "restart already sent for run 7")       # while the command runs
    go.set()
    first.join()
    assert answers == [(202, "")] and len(ran) == 1


def post(running, body, path="/restart", **headers):
    """POST /restart, or `path`: (status, answer as a dict)."""
    request = urllib.request.Request(f"http://127.0.0.1:{running.http_port}{path}", data=body, method="POST",
                                     headers=headers)
    try:
        with urllib.request.urlopen(request, timeout=10) as reply:
            return reply.status, json.loads(reply.read())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())


@pytest.fixture
def restarting(tmp_path):
    """The bridge with --launcher-lines -, a restart command and a fault command. Both are one
    script that plays faultctl: it appends its added words as one line to `running.ran` and
    prints "accepted"; while the file `running.fail` exists it does neither and exits 3; while
    `running.reject` exists it prints that file's text as the launcher's rejection, exit 1;
    while `running.slow` exists it first sleeps that file's number of seconds."""
    ran, fail, reject, slow = (tmp_path / name for name in ("ran", "fail", "reject", "slow"))
    script = tmp_path / "faultctl.py"
    script.write_text("import os, sys, time\n"
                      "ran, fail, reject, slow, kind = sys.argv[1:6]\n"
                      "if os.path.exists(fail): sys.exit(3)\n"
                      "if os.path.exists(slow): time.sleep(float(open(slow).read()))\n"
                      "open(ran, 'a').write(' '.join([kind] + sys.argv[6:]) + '\\n')\n"
                      "if os.path.exists(reject):\n"
                      "    print('rejected: ' + open(reject).read())\n"
                      "    sys.exit(1)\n"
                      "print('accepted')\n")
    command = " ".join(f"'{part}'" for part in (sys.executable, script, ran, fail, reject, slow))
    proc = start("--launcher-lines", "-", "--restart-command", command + " restart",
                 "--fault-command", command + " fault", stdin=subprocess.PIPE)
    try:
        first, second = proc.stdout.readline().split(), proc.stdout.readline().split()
        run = Running(proc, int(first[1].rsplit(":", 1)[1]), int(second[1].split(":")[2].split("/")[0]))
        run.ran, run.fail, run.reject, run.slow = ran, fail, reject, slow
        yield run
        for thing in run.opened:
            thing.close()
    finally:
        proc.kill()
        proc.wait()


def runs(running):
    return running.ran.read_text().count("\n") if running.ran.exists() else 0


def test_post_restart_sends_once_for_the_failed_current_run(restarting):
    assert post(restarting, b'{"runId":7}') == (409, {"sent": False, "reason": "no fresh supervisor status"})
    fresh(restarting, **FAILED)
    assert post(restarting, b'{"runId":6}') == (409, {"sent": False, "reason": "run 6 is not the current run"})
    assert runs(restarting) == 0

    restarting.fail.write_text("")
    fresh(restarting, **FAILED)
    assert post(restarting, b'{"runId":7}') == (502, {"sent": False, "reason": "restart command failed"})
    restarting.fail.unlink()
    assert runs(restarting) == 0
    restarting.reject.write_text("run not failed")                  # the launcher's rejection, in its words
    fresh(restarting, **FAILED)
    assert post(restarting, b'{"runId":7}') == (200, {"sent": True, "result": "rejected", "reason": "run not failed"})
    restarting.reject.unlink()
    restarting.ran.unlink()
    own = f"http://127.0.0.1:{restarting.http_port}"
    fresh(restarting, **FAILED)
    assert post(restarting, b'{"runId":7}', Origin=own) == (202, {"sent": True, "reason": ""})
    assert restarting.ran.read_text() == "restart 7\n"       # the run id is the command's one added word
    assert runs(restarting) == 1
    fresh(restarting, **FAILED)
    assert post(restarting, b'{"runId":7}') == (409, {"sent": False, "reason": "restart already sent for run 7"})
    assert runs(restarting) == 1

    fresh(restarting, runId=8)
    assert post(restarting, b'{"runId":8}') == (409, {"sent": False, "reason": "run 8 is not failed"})
    assert post(restarting, b'{"runId":7}') == (409, {"sent": False, "reason": "run 7 is not the current run"})

    say(restarting, status(**{**FAILED, "runId": 8}))
    time.sleep(1.3)                                                 # no status line since: stale
    assert post(restarting, b'{"runId":8}') == (409, {"sent": False, "reason": "no fresh supervisor status"})
    say(restarting, status(**{**FAILED, "runId": 8}))
    restarting.proc.stdin.close()                                   # the launcher is gone
    time.sleep(0.2)
    assert post(restarting, b'{"runId":8}') == (409, {"sent": False, "reason": "launcher output ended"})
    assert runs(restarting) == 1


@pytest.mark.parametrize("body", [b'{"runId":"7"}', b'{"runId":7.0}', b'{"runId":-1}', b'{"runId":true}', b'7',
                                  b'{"runId":7,"x":1}', b'{"runId":7', b'{"runId":7}' + b" " * 60, b""])
def test_post_restart_with_a_bad_body_or_a_foreign_origin_runs_nothing(restarting, body):
    say(restarting, status(**FAILED))
    time.sleep(0.2)
    code, answer = post(restarting, body)
    assert code == 400 and answer["sent"] is False
    for origin in ("http://evil.example", f"http://localhost:{restarting.http_port}", "null",
                   f"http://127.0.0.1:{restarting.http_port + 1}"):
        assert post(restarting, b'{"runId":7}', Origin=origin) == (403, {"sent": False, "reason": "foreign origin"})
    assert post(restarting, b'{"runId":7}', Origin="http://evil.example:8601",
                Host="evil.example:8601") == (403, {"sent": False, "reason": "foreign origin"})
    assert runs(restarting) == 0


def test_post_restart_through_a_forwarded_port_of_this_machine_is_sent(restarting):
    fresh(restarting, **FAILED)
    forwarded = f"127.0.0.1:{restarting.http_port + 1}"                # what the browser used; Host says so
    assert post(restarting, b'{"runId":7}', Origin="http://" + forwarded,
                Host=forwarded) == (202, {"sent": True, "reason": ""})
    assert runs(restarting) == 1


@lines_only
def test_post_restart_without_a_restart_command_has_no_control_route(running):
    say(running, status(**FAILED))
    time.sleep(0.2)
    assert post(running, b'{"runId":7}') == (409, {"sent": False, "reason": "no control route"})


def test_restart_command_gets_none_of_the_launchers_lines(tmp_path):
    """The command's stdin is not the bridge's: a command that reads its stdin takes nothing
    from the launcher's stream."""
    got = tmp_path / "got"
    script = tmp_path / "read.py"
    script.write_text("import sys\nopen(sys.argv[1], 'wb').write(sys.stdin.buffer.read())\nprint('accepted')\n")
    proc = start("--launcher-lines", "-", "--restart-command", f"'{sys.executable}' '{script}' '{got}'",
                 stdin=subprocess.PIPE)
    try:
        first, second = proc.stdout.readline().split(), proc.stdout.readline().split()
        run = Running(proc, int(first[1].rsplit(":", 1)[1]), int(second[1].split(":")[2].split("/")[0]))
        fresh(run, **FAILED)
        assert post(run, b'{"runId":7}')[0] == 202
        assert got.read_bytes() == b""
        fresh(run, runId=8)
        assert post(run, b'{"runId":8}')[1]["reason"] == "run 8 is not failed"     # the stream is still read
    finally:
        proc.kill()
        proc.wait()


# Faults: POST /fault/<name>.

def test_fault_verdict_names_the_first_rule_that_fails():
    sup = bridge.parse_status(status()[8:])                         # run 7 Running, classifier 1
    verdict = bridge.fault_verdict
    assert verdict(sup, 0, True, 7, None, False) is None
    assert verdict(sup, 0, True, 7, 1, False) is None
    assert verdict(sup, bridge.RESTART_STATUS_MAX_AGE_MS, True, 7, 1, False) is None
    assert verdict(sup, 0, False, 6, 2, True) == "launcher output ended"
    assert verdict(None, 0, True, 7, 1, True) == "no fresh supervisor status"
    assert verdict(sup, bridge.RESTART_STATUS_MAX_AGE_MS + 1, True, 6, 2, True) == "no fresh supervisor status"
    assert verdict(sup, 0, True, 6, 2, True) == "run 6 is not the current run"
    for run in ("Failed", "WaitingForForce"):
        other = bridge.parse_status(status(run=run, classifier=0)[8:])
        assert verdict(other, 0, True, 7, 2, True) == "run 7 is not running"
        assert verdict(other, 0, True, 7, None, False) == "run 7 is not running"
    none = bridge.parse_status(status(classifier=0)[8:])
    assert verdict(none, 0, True, 7, 1, True) == "no classifier"
    assert verdict(none, 0, True, 7, 0, True) == "no classifier"    # 0 names no classifier
    assert verdict(none, 0, True, 7, None, False) is None           # a sensor fault names none
    assert verdict(sup, 0, True, 7, 2, True) == "classifier 2 is not the current classifier"
    assert verdict(sup, 0, True, 7, 0, True) == "classifier 0 is not the current classifier"
    assert verdict(sup, 0, True, 7, 1, True) == "another request is waiting for its answer"
    assert verdict(sup, 0, True, 7, None, True) == "another request is waiting for its answer"


def test_launcher_answer_takes_the_launchers_words_as_received_or_says_no_answer():
    answer = bridge.launcher_answer
    assert answer(0, "accepted") == ("accepted", "")
    assert answer(1, "rejected: sensor fault active") == ("rejected", "sensor fault active")
    assert answer(1, "rejected: a reason no list here knows") == ("rejected", "a reason no list here knows")
    assert answer(1, "rejected: " + "x" * 80) == ("rejected", "x" * 80)
    assert answer(None, "time limit") == ("no answer", "time limit")
    assert answer(None, "command not started") == ("no answer", "command not started")
    assert answer(3, "no launcher: No such file or directory") == ("no answer", "no launcher: No such file or directory")
    assert answer(3, "no answer: Connection timed out") == ("no answer", "no answer: Connection timed out")
    assert answer(255, "") == ("no answer", "exit status 255, no output")
    assert answer(0, "") == ("no answer", "exit status 0, no output")
    assert answer(1, "accepted") == ("no answer", "accepted")                    # line and status disagree
    assert answer(0, "rejected: no classifier") == ("no answer", "rejected: no classifier")
    assert answer(0, "accepted ") == ("no answer", "accepted ")
    assert answer(1, "rejected: ") == ("no answer", "rejected: ")                # no text
    assert answer(1, "rejected: " + "x" * 81) == ("no answer", ("rejected: " + "x" * 81)[:80])
    assert answer(1, "rejected: tab\there") == ("no answer", "rejected: tab?here")
    assert answer(2, "\x1b[31mred�") == ("no answer", "?[31mred?")
    assert answer(-9, "y" * 200) == ("no answer", "y" * 80)


def test_run_command_gives_the_exit_status_and_the_first_line_and_kills_at_the_limit(tmp_path):
    def run(code, limit=5.0):
        return bridge.run_command([sys.executable, "-c", code], limit)

    assert run("print('accepted')") == (0, "accepted")
    assert run("import sys; print('rejected: no classifier'); print('more'); sys.exit(1)") == (1, "rejected: no classifier")
    assert run("import sys; sys.stdout.write('no newline'); sys.exit(3)") == (3, "no newline")
    assert run("import sys; sys.exit(255)") == (255, "")
    assert run("import sys; sys.stdout.buffer.write(b'a\\xff\\r\\nb')") == (0, "a�")
    assert run("print('z' * 5000)") == (0, "z" * bridge.FAULT_OUTPUT_MAX)
    assert run("import sys; print(repr(sys.stdin.read()))") == (0, "''")          # stdin from nowhere
    assert bridge.run_command([str(tmp_path / "no-such-program")]) == (None, "command not started")
    # At the limit the command and a child that holds its stdout are both killed: the answer
    # comes at the limit, not when the child would have ended.
    mark = tmp_path / "survived"
    child = f"import time; time.sleep(3); open({str(mark)!r}, 'w')"
    began = time.monotonic()
    assert run("import subprocess, sys, time\n"
               f"subprocess.Popen([sys.executable, '-c', {child!r}])\n"
               "print('accepted', flush=True)\ntime.sleep(30)\n", 0.5) == (None, "time limit")
    assert time.monotonic() - began < 2.5
    time.sleep(3.2)
    assert not mark.exists()


def test_feed_fault_runs_the_command_inside_the_call_and_gives_the_launchers_answer():
    clock = Clock()
    ran = []
    ends = [(0, "accepted")]

    def run(words):
        ran.append(words)
        return ends[0]

    assert bridge.Feed("RecordedEmg", ["cmd"]).fault("noise", 7, None, run, clock) == (409, "refused", "no control route")
    feed = bridge.Feed("RecordedEmg", fault_command=["cmd", "fault"])
    assert feed.fault("noise", 7, None, run, clock) == (409, "refused", "launcher output ended")
    feed.launcher(True)
    assert feed.fault("noise", 7, None, run, clock) == (409, "refused", "no fresh supervisor status")
    assert feed.take_launcher(status(), clock)
    clock.now += 1.2
    assert feed.fault("noise", 7, None, run, clock) == (409, "refused", "no fresh supervisor status")
    assert feed.take_launcher(status(), clock)
    assert feed.fault("noise", 6, None, run, clock) == (409, "refused", "run 6 is not the current run")
    assert feed.fault("kill-classifier", 7, 2, run, clock) == (409, "refused", "classifier 2 is not the current classifier")
    assert ran == [] and feed.fault_open is False

    assert feed.fault("kill-classifier", 7, 1, run, clock) == (202, "accepted", "")
    assert feed.fault("freeze-classifier", 7, 1, run, clock) == (202, "accepted", "")
    assert feed.fault("noise", 7, None, run, clock) == (202, "accepted", "")
    assert feed.fault("flatline", 7, None, run, clock) == (202, "accepted", "")
    assert feed.fault("flood", 7, None, run, clock) == (202, "accepted", "")
    assert ran == [["cmd", "fault", "kill-classifier", "7", "1"], ["cmd", "fault", "freeze-classifier", "7", "1"],
                   ["cmd", "fault", "noise", "7"], ["cmd", "fault", "flatline", "7"], ["cmd", "fault", "flood", "7"]]
    ends[0] = (1, "rejected: sensor fault active")
    assert feed.fault("noise", 7, None, run, clock) == (200, "rejected", "sensor fault active")
    ends[0] = (1, "rejected: load active")
    assert feed.fault("flood", 7, None, run, clock) == (200, "rejected", "load active")
    ends[0] = (3, "no launcher: No such file or directory")
    assert feed.fault("noise", 7, None, run, clock) == (504, "no answer", "no launcher: No such file or directory")
    ends[0] = (None, "time limit")
    assert feed.fault("noise", 7, None, run, clock) == (504, "no answer", "time limit")
    ends[0] = (0, "something else")
    assert feed.fault("noise", 7, None, run, clock) == (504, "no answer", "something else")
    assert len(ran) == 10 and feed.fault_open is False              # no retry; released each way

    def broken(words):
        raise RuntimeError("runner broke")

    with pytest.raises(RuntimeError):
        feed.fault("noise", 7, None, broken, clock)
    assert feed.fault_open is False                                 # released that way too
    ends[0] = (0, "accepted")
    assert feed.fault("noise", 7, None, run, clock) == (202, "accepted", "")       # nothing is remembered

    assert feed.take_launcher(status(classifier=0), clock)          # the classifier ended, none yet
    assert feed.fault("kill-classifier", 7, 1, run, clock) == (409, "refused", "no classifier")
    assert feed.take_launcher(status(classifier=2), clock)
    assert feed.fault("freeze-classifier", 7, 1, run, clock) == (409, "refused", "classifier 1 is not the current classifier")
    assert feed.take_launcher(status(**FAILED), clock)
    assert feed.fault("flatline", 7, None, run, clock) == (409, "refused", "run 7 is not running")
    assert feed.fault("flood", 7, None, run, clock) == (409, "refused", "run 7 is not running")
    assert len(ran) == 11


def test_one_open_fault_request_blocks_every_other_and_not_a_restart():
    feed = bridge.Feed("RecordedEmg", ["cmd", "restart"], fault_command=["cmd"])
    feed.launcher(True)
    assert feed.take_launcher(status())
    ran = []
    inside = threading.Event()
    go = threading.Event()

    def slow(words):
        ran.append(words)
        inside.set()
        go.wait(5)
        return 0, "accepted"

    answers = []
    first = threading.Thread(target=lambda: answers.append(feed.fault("noise", 7, None, slow)))
    first.start()
    assert inside.wait(5)
    waiting = (409, "refused", "another request is waiting for its answer")
    assert feed.fault("noise", 7, None, slow) == waiting                           # while the command runs
    assert feed.fault("flatline", 7, None, slow) == waiting
    assert feed.fault("flood", 7, None, slow) == waiting
    assert feed.fault("kill-classifier", 7, 1, slow) == waiting
    assert feed.fault("kill-classifier", 7, 2, slow)[2] == "classifier 2 is not the current classifier"
    assert feed.take_launcher(status(**FAILED))                                    # the run fails meanwhile
    restarts = []
    assert feed.restart(7, lambda words: restarts.append(words) or (0, "accepted")) == (202, "")
    assert restarts == [["cmd", "restart", "7"]]                                   # a restart is not counted
    go.set()
    first.join()
    assert answers == [(202, "accepted", "")] and len(ran) == 1 and feed.fault_open is False

    assert feed.take_launcher(status())                                            # an open flood blocks noise
    inside.clear()
    go.clear()
    answers.clear()
    first = threading.Thread(target=lambda: answers.append(feed.fault("flood", 7, None, slow)))
    first.start()
    assert inside.wait(5)
    assert feed.fault("noise", 7, None, slow) == waiting
    go.set()
    first.join()
    assert answers == [(202, "accepted", "")] and ran[1:] == [["cmd", "flood", "7"]] and feed.fault_open is False


def test_replay_accepts_no_fault_and_never_calls_the_command_runner():
    feed = bridge.Feed("RecordedEmg", fault_command=["never"], replay=True)
    feed.launcher_open = True
    feed.status, feed.status_at = json.loads(status()[8:]), time.monotonic()
    ran = []
    for action, classifier in (("kill-classifier", 1), ("freeze-classifier", 1), ("noise", None), ("flatline", None),
                               ("flood", None)):
        assert feed.fault(action, 7, classifier, run=ran.append) == (409, "refused", "telemetry replay")
    assert ran == [] and feed.fault_open is False


KILL, FREEZE, NOISE, FLAT = "/fault/kill-classifier", "/fault/freeze-classifier", "/fault/noise", "/fault/flatline"
FLOOD = "/fault/flood"
BOTH = b'{"runId":7,"classifier":1}'
ACCEPTED = (202, {"sent": True, "result": "accepted", "reason": ""})


def refused(code, reason):
    return code, {"sent": False, "result": "refused", "reason": reason}


def words(running):
    return running.ran.read_text().splitlines() if running.ran.exists() else []


def test_post_fault_runs_the_command_with_the_bridges_own_words_and_gives_its_answer(restarting):
    assert post(restarting, b'{"runId":7}', NOISE) == refused(409, "no fresh supervisor status")
    own = f"http://127.0.0.1:{restarting.http_port}"
    fresh(restarting)
    assert post(restarting, BOTH, KILL, Origin=own) == ACCEPTED
    fresh(restarting)
    assert post(restarting, b'{"classifier":1,"runId":7}', FREEZE) == ACCEPTED
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', NOISE) == ACCEPTED
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLAT) == ACCEPTED
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLOOD) == ACCEPTED
    assert words(restarting) == ["fault kill-classifier 7 1", "fault freeze-classifier 7 1", "fault noise 7",
                                 "fault flatline 7", "fault flood 7"]

    restarting.reject.write_text("sensor fault active")
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', NOISE) == (200, {"sent": True, "result": "rejected",
                                                             "reason": "sensor fault active"})
    restarting.reject.write_text("words this bridge has never seen")
    fresh(restarting)
    assert post(restarting, BOTH, KILL)[1]["reason"] == "words this bridge has never seen"
    restarting.reject.write_text("load active")
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLOOD) == (200, {"sent": True, "result": "rejected",
                                                             "reason": "load active"})
    restarting.reject.unlink()
    assert len(words(restarting)) == 8
    restarting.fail.write_text("")
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLAT) == (504, {"sent": True, "result": "no answer",
                                                            "reason": "exit status 3, no output"})
    restarting.fail.unlink()
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLAT) == ACCEPTED                      # may be asked for again
    assert len(words(restarting)) == 9

    fresh(restarting)
    assert post(restarting, b'{"runId":6}', NOISE) == refused(409, "run 6 is not the current run")
    assert post(restarting, b'{"runId":7,"classifier":2}', KILL) == refused(409, "classifier 2 is not the current classifier")
    fresh(restarting, classifier=0)
    assert post(restarting, BOTH, FREEZE) == refused(409, "no classifier")
    fresh(restarting, **FAILED)
    assert post(restarting, b'{"runId":7}', NOISE) == refused(409, "run 7 is not running")
    assert post(restarting, b'{"runId":7}', FLOOD) == refused(409, "run 7 is not running")
    say(restarting, status())
    restarting.proc.stdin.close()                                   # the launcher is gone
    time.sleep(0.2)
    assert post(restarting, b'{"runId":7}', NOISE) == refused(409, "launcher output ended")
    assert len(words(restarting)) == 9


@pytest.mark.parametrize("path, body", [
    (NOISE, b'{"runId":"7"}'), (NOISE, b'{"runId":7.0}'), (NOISE, b'{"runId":-1}'), (NOISE, b'{"runId":true}'),
    (NOISE, b'7'), (NOISE, BOTH), (FLAT, b'{"runId":7,"x":1}'), (FLAT, b'{"runId":7'), (FLAT, b""),
    (NOISE, b'{"runId":7}' + b" " * 60), (KILL, b'{"runId":7}'), (KILL, b'{"classifier":1}'),
    (KILL, b'{"runId":7,"classifier":"1"}'), (FREEZE, b'{"runId":7,"classifier":1.0}'),
    (FREEZE, b'{"runId":7,"classifier":-1}'), (FREEZE, b'{"runId":7,"classifier":1,"action":"noise"}'),
    (KILL, b'{"runId":7,"classifier":1}' + b" " * 40), (FLOOD, BOTH), (FLOOD, b'{"runId":"7"}'),
    (FLOOD, b'{"runId":7,"action":"noise"}')])
def test_post_fault_with_a_bad_body_or_a_foreign_origin_runs_nothing(restarting, path, body):
    say(restarting, status())
    time.sleep(0.2)
    code, answer = post(restarting, body, path)
    assert code == 400 and answer["sent"] is False and answer["result"] == "refused"
    assert answer["reason"] == ('body is not {"runId":N,"classifier":N}' if path in (KILL, FREEZE)
                                else 'body is not {"runId":N}')
    good = BOTH if path in (KILL, FREEZE) else b'{"runId":7}'
    for origin in ("http://evil.example", f"http://localhost:{restarting.http_port}", "null",
                   f"http://127.0.0.1:{restarting.http_port + 1}"):
        assert post(restarting, good, path, Origin=origin) == refused(403, "foreign origin")
    assert post(restarting, good, path, Origin="http://evil.example:8601",
                Host="evil.example:8601") == refused(403, "foreign origin")
    assert words(restarting) == []


@pytest.mark.parametrize("path", ["/fault/rogue", "/fault/dropout", "/fault/", "/fault",
                                  "/fault/noise/", "/fault/noise?x=1", "/fault/Noise", "/fault/restart",
                                  "/fault/kill-classifier/../noise", "/fault/noise%20"])
def test_no_other_path_under_fault_is_a_route(restarting, path):
    say(restarting, status())
    time.sleep(0.2)
    conn = http.client.HTTPConnection("127.0.0.1", restarting.http_port, timeout=10)
    conn.request("POST", path, body=BOTH)
    assert conn.getresponse().status == 404
    conn.close()
    conn = http.client.HTTPConnection("127.0.0.1", restarting.http_port, timeout=10)
    conn.request("GET", NOISE)                                      # a fault route is POST only
    assert conn.getresponse().status == 404
    conn.close()
    assert words(restarting) == []


@lines_only
def test_post_fault_without_a_fault_command_has_no_control_route(running):
    say(running, status())
    time.sleep(0.2)
    assert post(running, b'{"runId":7}', NOISE) == refused(409, "no control route")


def test_a_second_fault_while_one_waits_is_refused_and_page_clients_add_no_command_run(restarting):
    """One open request for the whole bridge; a page client that connects, a second one, and a
    stream closed and opened again send nothing."""
    restarting.slow.write_text("1.5")
    fresh(restarting)
    answers = []
    first = threading.Thread(target=lambda: answers.append(post(restarting, b'{"runId":7}', NOISE)))
    first.start()
    time.sleep(0.5)                                                 # the first command is sleeping
    fresh(restarting)
    waiting = refused(409, "another request is waiting for its answer")
    assert post(restarting, b'{"runId":7}', FLAT) == waiting
    assert post(restarting, BOTH, KILL) == waiting
    one = restarting.page()                                         # page clients while it waits
    two = restarting.page()
    one.close()
    again = restarting.page()
    say(restarting, status())                                       # status lines keep coming meanwhile
    first.join()
    restarting.slow.unlink()
    assert answers == [ACCEPTED] and words(restarting) == ["fault noise 7"]
    late = restarting.page()                                        # and after the answer
    time.sleep(0.5)
    assert words(restarting) == ["fault noise 7"]                   # none of them ran anything
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLAT) == ACCEPTED       # released: the next one passes
    assert words(restarting) == ["fault noise 7", "fault flatline 7"]
    for page in (two, again, late):
        assert page.head is None or " 200 " in page.head.splitlines()[0]


def test_a_client_that_goes_away_before_the_answer_releases_the_open_request(restarting):
    restarting.slow.write_text("1.0")
    fresh(restarting)
    conn = http.client.HTTPConnection("127.0.0.1", restarting.http_port, timeout=10)
    conn.request("POST", NOISE, body=b'{"runId":7}')
    time.sleep(0.3)
    conn.sock.close()                                               # gone before the answer
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLAT) == refused(409, "another request is waiting for its answer")
    time.sleep(1.2)                                                 # the command ended by itself
    restarting.slow.unlink()
    assert words(restarting) == ["fault noise 7"]                   # run once, not again
    fresh(restarting)
    assert post(restarting, b'{"runId":7}', FLAT) == ACCEPTED


def test_the_frame_carries_the_classifiers_number_from_the_status_line(restarting):
    sender = restarting.sender()
    time.sleep(0.1)
    page = restarting.page()
    assert page.wait_for(lambda: page.head is not None)
    send(sender, line(1))
    assert page.wait_for(lambda: len(page.frames()) == 1)
    say(restarting, status(classifier=3))
    assert page.wait_for(lambda: page.frames()[-1]["sup"] is not None)
    assert page.frames()[-1]["sup"]["classifier"] == 3
    say(restarting, status(classifier=0))
    assert page.wait_for(lambda: page.frames()[-1]["sup"]["classifier"] == 0)


def test_replay_answers_every_fault_route_409_whatever_the_body(tmp_path):
    path = tmp_path / "rec.jsonl"
    path.write_text(recording())
    proc = subprocess.Popen([sys.executable, str(ROOT / "host" / "bridge.py"), "--replay", str(path),
                             "--http-port", "0"], stdout=subprocess.PIPE, text=True, stdin=subprocess.DEVNULL)
    try:
        proc.stdout.readline()
        run = Running(proc, 0, int(proc.stdout.readline().split()[1].split(":")[2].split("/")[0]))
        for route in (KILL, FREEZE, NOISE, FLAT, FLOOD):
            for body in (BOTH, b'{"runId":7}', b"not json"):
                assert post(run, body, route) == refused(409, "telemetry replay")
            assert post(run, BOTH, route, Origin="http://evil.example") == refused(403, "foreign origin")
    finally:
        proc.kill()
        proc.wait()


# Recording (--record) and replay (--replay).

def recorded(path):
    return [json.loads(text) for text in Path(path).read_text().splitlines()]


def recording_feed(path, clock):
    return bridge.Feed("Fixture", recorder=bridge.Recorder(path, "Fixture", clock, wall="2026-12-08T10:00:00Z"))


def test_recording_holds_marks_frames_and_events_in_order_with_their_times(tmp_path):
    clock = Clock()
    path = tmp_path / "rec.jsonl"
    feed = recording_feed(path, clock)
    clock.now += 0.25
    feed.opened(clock)
    clock.now += 0.01
    assert feed.take(line(1, force=5), clock)
    clock.now += 0.04
    assert feed.take_launcher(status(), clock)
    clock.now += 0.1
    assert feed.take_launcher(events([step(10, 500)], lost=[7, 4, 7, 9]), clock)
    feed.launcher(True, clock)
    feed.launcher(False, clock)
    clock.now += 1.0
    feed.closed(clock)
    feed.stop(clock)
    first, *rest = recorded(path)
    assert first == {"rec": 1, "kind": "start", "wall": "2026-12-08T10:00:00Z", "source": "Fixture"}
    assert [(r["t"], r["kind"]) for r in rest] == [(250, "mark"), (260, "frame"), (300, "frame"), (400, "events"),
                                                   (400, "mark"), (1400, "mark"), (1400, "end")]
    assert [r["what"] for r in rest if r["kind"] == "mark"] == list(bridge.MARKS[:1] + bridge.MARKS[2:] + bridge.MARKS[1:2])
    assert rest[1]["frame"] == bridge.make_frame(json.loads(line(1, force=5)), "Fixture", 0)
    assert rest[2]["frame"]["sup"] == bridge.make_sup(json.loads(status()[8:]), 0)
    assert rest[2]["frame"]["source"] == "RecordedEmg"       # the launcher's, from its status line
    assert rest[3]["message"] == {"lost": {"first": at(4), "last": at(9)}, "events": [
        {"at": at(10), "tick": 500, "kind": "Step", "code": "TargetChanged", "a": "Active", "b": "Active"}]}
    assert rest[-1] == {"t": 1400, "kind": "end"}


def test_recording_keeps_the_lateness_measured_live(tmp_path):
    clock = Clock()
    feed = recording_feed(tmp_path / "rec.jsonl", clock)
    feed.take_launcher(status(), clock)                       # tickMs 10; no telemetry: no frame
    feed.take_launcher(events([step(1, 100)]), clock)
    clock.now += 0.9                                          # ticks say 100 ms later
    feed.take_launcher(events([step(2, 110)]), clock)
    assert [r["message"].get("lateMs") for r in recorded(tmp_path / "rec.jsonl")[1:]] == [None, 800]


def test_a_dropped_line_and_an_empty_batch_are_not_recorded(tmp_path):
    clock = Clock()
    feed = recording_feed(tmp_path / "rec.jsonl", clock)
    feed.report_to = io.StringIO()
    feed.opened(clock)
    assert not feed.take("{not json", clock)
    assert not feed.take_launcher("@status {broken", clock)
    assert feed.take_launcher(events([]), clock)
    assert feed.take(line(1), clock)
    rest = recorded(tmp_path / "rec.jsonl")[1:]
    assert [r["kind"] for r in rest] == ["mark", "frame"]
    assert rest[1]["frame"]["bad"] == 2


def test_an_existing_file_is_never_recorded_over(tmp_path):
    path = tmp_path / "rec.jsonl"
    path.write_text("kept\n")
    with pytest.raises(FileExistsError):
        bridge.Recorder(path, "Fixture")
    assert path.read_text() == "kept\n"
    done = subprocess.run([sys.executable, str(ROOT / "host" / "bridge.py"), "--record", str(path)],
                          capture_output=True, text=True, timeout=10)
    assert done.returncode == 2 and "never overwritten" in done.stderr and done.stdout == ""
    assert path.read_text() == "kept\n"


def test_a_write_error_ends_the_recording_with_one_report_and_the_feed_goes_on(tmp_path):
    clock = Clock()
    feed = recording_feed(tmp_path / "rec.jsonl", clock)
    feed.report_to = io.StringIO()
    feed.opened(clock)
    feed.recorder.file.close()              # the next write fails
    assert feed.take(line(1), clock) and feed.take(line(2), clock)
    feed.stop(clock)
    report = feed.report_to.getvalue()
    assert report.count("\n") == 1 and report.startswith("bridge: recording to ") and "incomplete" in report
    assert feed.frame()["sim"]["seq"] == 2
    assert [r["kind"] for r in recorded(tmp_path / "rec.jsonl")] == ["start", "mark"]    # no end line


FRAME_A = bridge.make_frame(json.loads(line(1, force=5)), "Fixture", 0)
FRAME_B = bridge.make_frame(json.loads(line(2, force=9)), "Fixture", 0)
ENTRY = {"at": at(10), "tick": 500, "kind": "Step", "code": "TargetChanged", "a": "Active", "b": "Active"}
LOST_RANGE = {"first": at(4), "last": at(9)}


def recording(*records, start=None):
    start = {"rec": 1, "kind": "start", "wall": "2026-12-08T10:00:00Z", "source": "Fixture"} if start is None else start
    return "".join((r if isinstance(r, str) else json.dumps(r)) + "\n" for r in (start,) + records)


def played(feed, records):
    """Plays `records` on a virtual clock. What a page client is owed after each record, as
    (virtual ms since the start, messages), and the waits asked for."""
    clock, waits, got = Clock(), [], []
    client = feed.client()
    start = clock.now
    got.append((0, owed(feed, client, clock)))

    def sleep(seconds):
        waits.append(round(seconds * 1000))
        clock.now += seconds

    class Watched:
        @staticmethod
        def replayed(kind, value):
            feed.replayed(kind, value)
            if kind in ("frame", "events") or value == "telemetry ended":   # the client is owed something
                got.append((round((clock.now - start) * 1000), owed(feed, client, clock)))

    bridge.play(Watched, records, clock, sleep)
    return got, waits


def test_replay_gives_the_frames_in_order_marked_replay_with_the_recorded_gaps(tmp_path):
    path = tmp_path / "rec.jsonl"
    path.write_text(recording(
        {"t": 250, "kind": "mark", "what": "telemetry connected"},
        {"t": 260, "kind": "frame", "frame": FRAME_A},
        {"t": 400, "kind": "events", "message": {"lost": LOST_RANGE, "lateMs": 800, "events": [ENTRY]}},
        {"t": 1900, "kind": "frame", "frame": FRAME_B},
        {"t": 2000, "kind": "mark", "what": "telemetry ended"},
        {"t": 2000, "kind": "end"}))
    records, reports, skipped, error = bridge.load_recording(path)
    assert (reports, skipped, error) == ([], 0, None)
    feed = bridge.Feed("RecordedEmg", replay=True)
    got, waits = played(feed, records)
    assert waits == [250, 10, 140, 1500, 100]
    assert got == [
        (0, [("frame", {"v": 1, "connected": False, "replay": True})]),
        (260, [("frame", {**FRAME_A, "replay": True})]),
        # the recorded lost range and lateness, unchanged; nothing is measured again
        (400, [("events", {"lost": LOST_RANGE, "events": []}), ("events", {"lateMs": 800, "events": [ENTRY]})]),
        (1900, [("frame", {**FRAME_B, "replay": True})]),
        (2000, [("frame", {"v": 1, "connected": False, "replay": True})]),
    ]
    # a second client joins where the replay is: told there is no telemetry, then the held events
    late = feed.client()
    assert owed(feed, late) == [("frame", {"v": 1, "connected": False, "replay": True})]
    assert owed(feed, late) == [("events", {"lost": LOST_RANGE, "events": []}),
                                ("events", {"lateMs": 800, "events": [ENTRY]})]
    assert feed.wait(late) == bridge.IDLE       # after the last line: only idle (one real second)


def closed_replay(tmp_path, *records, skipped_expected=None):
    """A replay of `records` played to its end on a virtual clock, closed as replay_loop does."""
    path = tmp_path / "rec.jsonl"
    path.write_text(recording(*records))
    recs, _, skipped, error = bridge.load_recording(path)
    assert error is None
    feed = bridge.Feed("RecordedEmg", replay=True)
    feed.rec_skipped = skipped
    client = feed.client()
    got, _ = played(feed, recs)
    feed.replay_closed(bridge.recording_end(recs))
    return feed, client, skipped


def test_a_replay_that_ends_with_its_end_line_closes_as_ended(tmp_path):
    feed, client, skipped = closed_replay(
        tmp_path, {"t": 5, "kind": "mark", "what": "telemetry connected"}, {"t": 6, "kind": "frame", "frame": FRAME_A},
        {"t": 9, "kind": "mark", "what": "telemetry ended"}, {"t": 9, "kind": "end"})
    assert skipped == 0
    closing = ("frame", {"v": 1, "connected": False, "replay": True, "recording": "ended", "recSkipped": 0})
    # the first client, owed the closing state once, then only idle
    assert owed(feed, client) == [("frame", {"v": 1, "connected": False, "replay": True})]
    assert owed(feed, client) == [closing]
    assert feed.wait(client) == bridge.IDLE
    # a client that joins after the end: told there is no telemetry, then the closing state
    late = feed.client()
    assert owed(feed, late) == [("frame", {"v": 1, "connected": False, "replay": True})]
    assert owed(feed, late) == [closing]
    assert feed.wait(late) == bridge.IDLE


def test_a_replay_without_its_end_line_closes_as_incomplete(tmp_path):
    feed, _, skipped = closed_replay(
        tmp_path, {"t": 5, "kind": "mark", "what": "telemetry connected"}, {"t": 6, "kind": "frame", "frame": FRAME_A})
    late = feed.client()     # joins after the end: connected, so no "ended" frame, then the closing state
    assert owed(feed, late) == [("frame", {"v": 1, "connected": False, "replay": True, "recording": "incomplete",
                                           "recSkipped": 0})]
    assert feed.wait(late) == bridge.IDLE


def test_an_end_line_in_the_middle_is_a_skipped_line_and_the_recording_incomplete(tmp_path):
    path = tmp_path / "rec.jsonl"
    path.write_text(recording({"t": 5, "kind": "mark", "what": "telemetry connected"}, ) +
                    json.dumps({"t": 6, "kind": "end"}) + "\n" +
                    json.dumps({"t": 7, "kind": "frame", "frame": FRAME_A}) + "\n")
    records, reports, skipped, error = bridge.load_recording(path)
    assert (skipped, error) == (1, None) and bridge.recording_end(records) == "incomplete"
    assert [kind for _, kind, _ in records] == ["mark", "frame"]
    assert reports == ["bridge: recording line 3 skipped: an end line before the last line"]


def test_skipped_lines_are_counted_on_every_frame_and_in_the_closing_state(tmp_path):
    feed, client, skipped = closed_replay(
        tmp_path, {"t": 5, "kind": "mark", "what": "telemetry connected"}, "damaged",
        {"t": 6, "kind": "frame", "frame": FRAME_A}, {"t": 9, "kind": "end"})
    assert skipped == 1
    assert feed.rec_skipped == 1
    late = feed.client()
    kinds = []
    for _ in range(4):
        got = feed.wait(late)
        if got == bridge.IDLE:
            break
        kinds += messages(got)
    assert kinds[-1] == ("frame", {"v": 1, "connected": False, "replay": True, "recording": "ended",
                                   "recSkipped": 1})
    # a recorded frame and a "telemetry ended" mark carry the count too
    feed2 = bridge.Feed("RecordedEmg", replay=True)
    feed2.rec_skipped = 2
    feed2.replayed("frame", json.dumps({**FRAME_A, "replay": True}).encode())
    c2 = feed2.client()
    feed2.replayed("frame", json.dumps({**FRAME_B, "replay": True}).encode())
    assert owed(feed2, c2) == [("frame", {**FRAME_B, "replay": True, "recSkipped": 2})]
    feed2.replayed("mark", "telemetry ended")
    assert owed(feed2, c2) == [("frame", {"v": 1, "connected": False, "replay": True, "recSkipped": 2})]


def test_a_live_bridge_sends_none_of_the_replay_keys():
    feed = bridge.Feed("Fixture")
    feed.opened()
    assert feed.take(line(1, force=5))
    client = feed.client()
    feed.take(line(2, force=5))
    for message in owed(feed, client):
        assert not {"recording", "recSkipped"} & set(message[1])
    assert feed.closing is None
    assert bridge.DOWN == b'data: {"v":1,"connected":false}\n\n'


def test_replay_waits_for_the_first_page_client():
    feed = bridge.Feed("RecordedEmg", replay=True)
    thread = threading.Thread(target=bridge.replay_loop, args=(feed, [(0, "frame", b'{"v":1}')]), daemon=True)
    thread.start()
    thread.join(0.2)
    assert thread.is_alive() and feed.replay_frame is None
    feed.client()
    thread.join(5)
    assert not thread.is_alive() and feed.replay_frame == b'{"v":1}'


def test_a_damaged_middle_line_is_skipped_and_reported_with_its_number(tmp_path):
    path = tmp_path / "rec.jsonl"
    path.write_text(recording(
        {"t": 0, "kind": "mark", "what": "telemetry connected"},
        '{"t":5,"kind":"frame","frame":{"v":1,"conn',
        {"t": 6, "kind": "frame", "frame": {**FRAME_A, "connected": False}},
        {"t": 7, "kind": "mark", "what": "something else"},
        {"t": -1, "kind": "end"},
        {"t": 8, "kind": "jump"},
        {"t": 9, "kind": "events", "message": {"events": "none"}},
        {"t": 10, "kind": "frame", "frame": FRAME_B}))
    records, reports, skipped, error = bridge.load_recording(path)
    assert error is None and skipped == 6
    assert [(t, kind) for t, kind, _ in records] == [(0, "mark"), (10, "frame")]
    assert reports == ["bridge: recording line 3 skipped: not JSON",
                       'bridge: recording line 4 skipped: "frame" is not a v1 frame',
                       'bridge: recording line 5 skipped: "what" is not one of ' + ", ".join(bridge.MARKS),
                       'bridge: recording line 6 skipped: "t" is not a count',
                       'bridge: recording line 7 skipped: "kind" is not one of frame, events, mark, end',
                       'bridge: recording line 8 skipped: "message" is not an events message']


def test_many_damaged_lines_give_eight_reports_and_the_count(tmp_path):
    path = tmp_path / "rec.jsonl"
    path.write_text(recording(*["x"] * 11))
    records, reports, skipped, error = bridge.load_recording(path)
    assert (records, error, skipped, len(reports)) == ([], None, 11, 9)
    assert reports[-1] == "bridge: 11 recording lines skipped; the first 8 are reported above"


@pytest.mark.parametrize("text", ["", "not json\n", '{"rec":2,"kind":"start"}\n', '{"rec":1,"kind":"frame"}\n',
                                  '{"rec":true,"kind":"start"}\n', '[1]\n'])
def test_a_wrong_first_line_ends_the_bridge_with_a_message(tmp_path, text):
    path = tmp_path / "rec.jsonl"
    path.write_text(text + json.dumps({"t": 1, "kind": "end"}) + "\n")
    assert bridge.load_recording(path)[3].endswith("is not a recording: the first line is not "
                                                   '{"rec":1,"kind":"start",...}')
    done = subprocess.run([sys.executable, str(ROOT / "host" / "bridge.py"), "--replay", str(path), "--http-port", "0"],
                          capture_output=True, text=True, timeout=10)
    assert done.returncode == 2 and "is not a recording" in done.stderr and done.stdout == ""


def test_a_missing_recording_ends_the_bridge_with_a_message(tmp_path):
    done = subprocess.run([sys.executable, str(ROOT / "host" / "bridge.py"), "--replay", str(tmp_path / "none")],
                          capture_output=True, text=True, timeout=10)
    assert done.returncode == 2 and "cannot read" in done.stderr and done.stdout == ""


@pytest.mark.parametrize("more", [["--record", "other.jsonl"], ["--launcher-lines", "-"],
                                  ["--restart-command", "true"], ["--fault-command", "true"]])
def test_replay_beside_an_argument_of_a_live_run_is_refused(tmp_path, more):
    path = tmp_path / "rec.jsonl"
    path.write_text(recording())
    done = subprocess.run([sys.executable, str(ROOT / "host" / "bridge.py"), "--replay", str(path), *more],
                          capture_output=True, text=True, timeout=10, cwd=tmp_path, stdin=subprocess.DEVNULL)
    assert done.returncode == 2 and f"--replay takes no {more[0]}" in done.stderr and done.stdout == ""
    assert not (tmp_path / "other.jsonl").exists()


def test_replay_accepts_no_restart_and_never_calls_the_command_runner():
    feed = bridge.Feed("RecordedEmg", restart_command=["never"], replay=True)
    feed.launcher_open = True
    feed.status, feed.status_at = json.loads(status(run="Failed", failReason="ForceStale")[8:]), time.monotonic()
    ran = []
    assert feed.restart(7, run=ran.append) == (409, "telemetry replay")
    assert ran == [] and feed.restarted == set()


def ageless(frame):
    """A frame without the age of its supervisor status."""
    if not frame.get("sup"):
        return frame
    return {**frame, "sup": {key: value for key, value in frame["sup"].items() if key != "ageMs"}}


def read_two(proc):
    return proc.stdout.readline().split(), proc.stdout.readline().split()


def test_round_trip_a_recorded_session_replays_to_a_page_and_takes_no_action(tmp_path):
    """Records a scripted session with the bridge as a process, stops it with SIGTERM, replays
    the file with a second bridge and compares what a page client receives."""
    path = tmp_path / "rec.jsonl"
    ran = tmp_path / "ran"
    proc = start("--launcher-lines", "-", "--record", str(path), "--restart-command",
                 f"'{sys.executable}' -c \"open(r'{ran}','a').write('x')\"", stdin=subprocess.PIPE)
    try:
        first, second = read_two(proc)
        live = Running(proc, int(first[1].rsplit(":", 1)[1]), int(second[1].split(":")[2].split("/")[0]))
        page = live.page()
        failed = status(run="Failed", failReason="ForceStale", mode="HOLD_SAFE")
        proc.stdin.write(failed + "\n" + events([step(10, 500)], lost=[7, 4, 7, 9]) + "\n")
        proc.stdin.flush()
        assert page.wait_for(lambda: page.batches())
        sock = live.sender()
        send(sock, line(1, force=5, run="Failed", runId=7))
        assert page.wait_for(lambda: any(f.get("sim", {}).get("seq") == 1 for f in page.frames()))
        time.sleep(0.2)
        send(sock, line(2, force=9, run="Failed", runId=7))
        assert page.wait_for(lambda: any(f.get("sim", {}).get("seq") == 2 for f in page.frames()))
        sock.close()
        assert page.wait_for(lambda: page.frames()[-1] == {"v": 1, "connected": False})
        live_frames, live_batches = page.frames(), page.batches()
        proc.terminate()
        assert proc.wait(10) == 143
    finally:
        proc.kill()
        proc.wait()
    lines = recorded(path)
    assert lines[0]["rec"] == 1 and lines[-1]["kind"] == "end"
    assert [r["kind"] for r in lines[1:-1]] == ["events", "mark", "frame", "frame", "mark"]

    proc = subprocess.Popen([sys.executable, str(ROOT / "host" / "bridge.py"), "--replay", str(path), "--http-port", "0"],
                            stdout=subprocess.PIPE, text=True)
    try:
        first, second = read_two(proc)
        assert first == ["replay", str(path)] and second[0] == "page"
        replay = Running(proc, None, int(second[1].split(":")[2].split("/")[0]))
        page = replay.page()
        # The replay ends with its closing state, sent once after the last record. It is waited
        # for, as the one state of the stream that stays: the moment at which the page holds
        # exactly the recorded frames lasts only until the closing state follows (here about
        # 10 ms after the last frame), too short to be met by asking again and again.
        assert page.wait_for(lambda: any("recording" in frame for frame in page.frames()))
        *replayed, closing = page.frames()
        assert closing == {"v": 1, "connected": False, "replay": True, "recording": "ended", "recSkipped": 0}
        assert len(replayed) == len(live_frames) and replayed[-1]["connected"] is False
        # The same frames, but a status age as recorded when the line was taken; the live
        # client's was read when its frame went out, up to one pacing interval later.
        assert [ageless(frame) for frame in replayed] == [ageless({**frame, "replay": True}) for frame in live_frames]
        for was, now in zip(live_frames, replayed):
            if was.get("sup"):
                assert 0 <= was["sup"]["ageMs"] - now["sup"]["ageMs"] <= 1000 * bridge.FRAME_MIN_S + 50
        assert page.batches() == live_batches
        gap = [t for t, item in page.items if isinstance(item, dict) and item.get("sim", {}).get("seq") in (1, 2)]
        assert gap[1] - gap[0] >= 0.15                          # the recorded 200 ms, not at once
        # the recorded run 7 is failed and its status is the newest: live this would be sent
        assert post(replay, b'{"runId":7}') == (409, {"sent": False, "reason": "telemetry replay"})
        assert post(replay, b'not a body') == (409, {"sent": False, "reason": "telemetry replay"})
        assert post(replay, b'{"runId":7}', Origin="http://evil.example")[0] == 403
        assert not ran.exists()
        assert page.wait_for(lambda: page.comments(), seconds=3)    # then only idle
        page.close()
    finally:
        proc.kill()
        proc.wait()
