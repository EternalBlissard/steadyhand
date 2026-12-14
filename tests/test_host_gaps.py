"""The two stamp tools and host_gaps.py on small hand-written runs, without QNX: bytes pass the
stamper unchanged, a line split over two reads, an unfinished last line; pairing of stamps
and lines and the NOT CHECKED cases; a new connection; the stop cut; classes from a made-up
load window and from a made-up flood window; events lateness against the bridge's own function."""
import collections
import json
import socket
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests"))
sys.path.insert(0, str(ROOT / "host"))
import bridge  # noqa: E402
import host_gaps as hg  # noqa: E402
import measure_report as mr  # noqa: E402
import stamp_lines  # noqa: E402
from test_measure_report import START_NS, loaded_run, small_run, write_flooded, write_loaded  # noqa: E402

MS = 1_000_000
OFFSET = 7_000_000_000_000      # host clock minus guest clock in these runs
STATUS = '@status {"v":1,"ms":%d,"tickMs":10}'


# ---------------------------------------------------------------------------------------
# tests/stamp_lines.py

def run_copy(pieces):
    pieces = list(pieces) + [b""]
    out, stamps = [], []
    clock = iter(range(100, 100 + len(pieces)))
    left = stamp_lines.copy(lambda: pieces.pop(0), out.append, stamps.append, clock=lambda: next(clock))
    return out, stamps, left


def test_stamper_passes_the_bytes_unchanged_in_the_pieces_they_came():
    pieces = [b'@status {"a":1}\n@events {"e":[]}\n', b"cpu-load   start\n\xff\xfe\n"]
    out, stamps, left = run_copy(pieces)
    assert out == pieces and left == 0
    assert stamps == ["100 15 status\n", "100 16 events\n", "101 16 other\n", "101 2 other\n"]


def test_a_line_split_over_two_reads_is_stamped_at_the_read_that_ends_it():
    out, stamps, left = run_copy([b"@sta", b'tus {"a":1}\n@ev', b"ents {}\n"])
    assert b"".join(out) == b'@status {"a":1}\n@events {}\n'
    assert stamps == ["101 15 status\n", "102 10 events\n"] and left == 0


def test_an_unfinished_last_line_is_copied_and_not_stamped():
    out, stamps, left = run_copy([b"@status {}\n@status {"])
    assert b"".join(out) == b"@status {}\n@status {"
    assert stamps == ["100 10 status\n"] and left == 9


def test_stamper_as_a_program(tmp_path):
    data = b'@status {"a":1}\nplain\n@events x'
    r = subprocess.run([sys.executable, str(ROOT / "tests" / "stamp_lines.py"), str(tmp_path / "s")],
                       input=data, capture_output=True)
    assert r.returncode == 0 and r.stdout == data
    rows = [line.split() for line in (tmp_path / "s").read_text().splitlines()]
    assert [row[1:] for row in rows] == [["15", "status"], ["5", "other"]]
    assert int(rows[0][0]) <= int(rows[1][0])
    assert subprocess.run([sys.executable, str(ROOT / "tests" / "stamp_lines.py")]).returncode == 2


# ---------------------------------------------------------------------------------------
# tests/telemetry_listen.py with a stamp file

def telemetry_text(seq, t_ns=0):
    return json.dumps({"v": 1, "seq": seq, "tNs": t_ns, "runId": 1, "run": "Running", "gen": 1, "echo": 1,
                       "joints": [0] * 5, "targets": [0] * 5, "force": 0, "limit": 0, "driven": True,
                       "object": None, "skipped": 0, "refused": 0}, separators=(",", ":"))


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def listen(tmp_path, with_stamps):
    port = free_port()
    args = [sys.executable, str(ROOT / "tests" / "telemetry_listen.py"), str(port), "1.5"]
    if with_stamps:
        args.append(str(tmp_path / "t.stamps"))
    p = subprocess.Popen(args, stdout=subprocess.PIPE, text=True)
    for send in ([telemetry_text(1).encode() + b"\n" + telemetry_text(2).encode()[:20],
                  telemetry_text(2).encode()[20:] + b"\n"],
                 [telemetry_text(5).encode() + b"\nunfinished"]):
        for _ in range(100):
            try:
                c = socket.create_connection(("127.0.0.1", port), timeout=1)
                break
            except OSError:
                time.sleep(0.02)
        with c:
            for piece in send:
                c.sendall(piece)
                time.sleep(0.1)
    out, _ = p.communicate(timeout=10)
    return p.returncode, out


def test_listener_stamps_every_complete_line_and_prints_what_it_printed_before(tmp_path):
    code, out = listen(tmp_path, True)
    plain_code, plain_out = listen(tmp_path, False)
    assert (code, out) == (plain_code, plain_out) and code == 0
    assert "3 line(s) on 2 connection(s); 1 gap(s) in seq" in out and "1 unfinished line(s)" in out
    rows = [line.split() for line in (tmp_path / "t.stamps").read_text().splitlines()]
    assert [row[1:] for row in rows] == [["1", "1"], ["1", "2"], ["2", "5"]]
    stamps = [int(row[0]) for row in rows]
    assert stamps == sorted(stamps) and stamps[1] - stamps[0] > 50 * MS


# ---------------------------------------------------------------------------------------
# tests/host_gaps.py

def write_host_files(directory, telemetry, launcher, stop_ms=10_000, cut_stamps=0):
    """telemetry: [(arrival ms after START, connection, seq, tNs ms after START)];
    launcher: [(arrival ms after START, text)]. Host stamps are guest time plus OFFSET."""
    def host_ns(at_ms):
        return START_NS + OFFSET + round(at_ms * MS)

    (directory / "telemetry.txt").write_text(
        "".join(telemetry_text(seq, START_NS + round(t * MS)) + "\n" for _, _, seq, t in telemetry))
    rows = [f"{host_ns(at)} {conn} {seq}\n" for at, conn, seq, _ in telemetry]
    (directory / "telemetry.stamps").write_text("".join(rows[:len(rows) - cut_stamps]))
    (directory / "status-lines.txt").write_text("".join(text + "\n" for _, text in launcher))
    (directory / "status.stamps").write_text("".join(
        f"{host_ns(at)} {len(text.encode())} "
        f"{'status' if text.startswith('@status ') else 'events' if text.startswith('@events ') else 'other'}\n"
        for at, text in launcher))
    if stop_ms is not None:
        with open(directory / "host.txt", "a") as f:
            f.write(f"stop_host_ns {host_ns(stop_ms)}\n")
    return directory


def events(ms, tick):
    return '@events {"v":1,"ms":%d,"e":[[1,1,%d,2,0,0,0]]}' % (ms, tick)


TELEMETRY = [(0, 1, 1, 0), (20, 1, 2, 20), (45, 1, 3, 40), (60.5, 1, 4, 60),
             (400, 2, 9, 395), (420, 2, 10, 415), (11_000, 2, 11, 10_990)]
LAUNCHER = [(-5, STATUS % 1), (10, STATUS % 2), (10, '@events {"v":1,"ms":2,"e":[]}'),
            (30, "a line of some child"), (310, STATUS % 3), (11_005, STATUS % 4)]


def values(gaps, key, cls=None):
    return [round(x, 3) for x, _, c in gaps.values[key] if cls is None or c == cls]


def test_gaps_of_a_small_unloaded_run(tmp_path):
    run_dir = write_host_files(small_run().write(tmp_path / "run1"), TELEMETRY, LAUNCHER)
    g = hg.load_gaps(run_dir)
    # The line that arrived after the stop (11000 ms) and the gap to it are left out; the gap
    # from line 4 to line 9 crosses a new connection and is counted apart.
    assert values(g, "H1") == [20, 25, 15.5, 20]
    assert g.across == [339.5]
    assert values(g, "H2") == [15, 300]
    # Telemetry and status lines from the first telemetry line on: 0, 10, 20, 45, 60.5, 310, 400, 420.
    assert values(g, "H3") == [10, 10, 25, 15.5, 249.5, 90, 20]
    # Delays 0, 0, 5, 0.5, 5, 5 ms: the smallest is the clock offset.
    assert values(g, "H5") == [0, 0, 5, 0.5, 5, 5]
    assert g.facts["clock offset used, ns"] == OFFSET
    assert (g.facts["telemetry lines"], g.facts["connections"]) == (6, 2)
    assert (g.facts["@status lines"], g.facts["@events lines"], g.facts["other launcher lines"]) == (3, 1, 1)
    assert g.facts["telemetry lines after the stop, left out"] == 1
    assert g.facts["launcher lines after the stop, left out"] == 1
    assert {c for key in g.values for _, _, c in g.values[key]} == {"all"}


def test_runs_that_do_not_pair_are_not_checked(tmp_path):
    def why(name, **changes):
        run_dir = small_run().write(tmp_path / name)
        write_host_files(run_dir, TELEMETRY, LAUNCHER, **{k: v for k, v in changes.items() if k in ("stop_ms", "cut_stamps")})
        if "edit" in changes:
            path, old, new = changes["edit"]
            text = (run_dir / path).read_text()
            assert old in text
            (run_dir / path).write_text(text.replace(old, new, 1))
        try:
            hg.load_gaps(run_dir)
        except hg.NotChecked as e:
            return str(e)
        return None

    assert why("a") is None
    assert why("b", cut_stamps=1) == "telemetry.txt has 7 lines, telemetry.stamps has 6"
    assert why("c", stop_ms=None) == "no stop_host_ns line in host.txt"
    assert why("d", edit=("telemetry.stamps", " 1 3\n", " 1 4\n")) == "telemetry line 3: seq 3, its stamp says 4"
    falling = f"{START_NS + OFFSET + 45 * MS} 1 3"
    assert why("e", edit=("telemetry.stamps", falling, f"{START_NS + OFFSET + 19 * MS} 1 3")) == \
        "telemetry.stamps line 3: the stamp is smaller than the one before"
    assert why("f", edit=("status.stamps", " other\n", " status\n")).startswith("status-lines.txt line 4: 20 bytes, other;")
    assert why("g", edit=("status-lines.txt", "a line of some child\n", "")) == \
        "status-lines.txt has 5 complete lines, status.stamps has 6"
    assert why("h", stop_ms=-1) == "no telemetry line before stop_host_ns"


def test_classes_come_from_the_guest_time_of_the_later_line(tmp_path):
    # One load from 30 to 50 ms of the made-up run; "after a load" ends at 1050 ms.
    telemetry = [(0, 1, 1, 0), (29, 1, 2, 29), (31, 1, 3, 30), (51, 1, 4, 50), (52, 1, 5, 50.001),
                 (1051, 1, 6, 1050), (1500, 1, 7, 1050.001)]
    launcher = [(20, STATUS % 1), (40, STATUS % 2), (300, STATUS % 3), (1300, STATUS % 4)]
    run_dir = write_host_files(write_loaded(loaded_run(), tmp_path / "run1"), telemetry, launcher)
    run = mr.load_run(run_dir, 10000)
    g = hg.load_gaps(run_dir, run.loads)
    assert g.loaded
    assert values(g, "H1", "between") == [29, 449]
    assert values(g, "H1", "in") == [2, 20]
    assert values(g, "H1", "after") == [1, 999]
    # A status line's guest time is its arrival minus the clock offset (here exactly 0 ms off).
    assert values(g, "H2", "in") == [20] and values(g, "H2", "after") == [260] and values(g, "H2", "between") == [1000]
    assert values(g, "H5", "in") == [1, 1] and values(g, "H5", "between") == [0, 0, 449.999]
    assert len(values(g, "H3")) == len(telemetry) + len(launcher) - 1


def test_a_run_under_the_flood_takes_the_flood_windows_and_their_class_texts(tmp_path):
    # One flood from 30 to 50 ms of the made-up run, as the load of the test above.
    telemetry = [(0, 1, 1, 0), (29, 1, 2, 29), (31, 1, 3, 30), (51, 1, 4, 50), (52, 1, 5, 50.001),
                 (1051, 1, 6, 1050), (1500, 1, 7, 1050.001)]
    launcher = [(20, STATUS % 1), (40, STATUS % 2), (45, STATUS % 3), (300, STATUS % 4), (1300, STATUS % 5)]
    series = tmp_path / "series"
    run_dir = write_host_files(write_flooded(loaded_run(), series / "run1"), telemetry, launcher)
    run = mr.load_run(run_dir, 10000)
    g = hg.load_gaps(run_dir, run.loads)
    assert g.loaded and g.kind == "flood"
    assert values(g, "H1", "in") == [2, 20] and values(g, "H1", "after") == [1, 999]
    assert values(g, "H2", "in") == [20, 5] and values(g, "H2", "after") == [255] and values(g, "H2", "between") == [1000]
    r = subprocess.run([sys.executable, str(ROOT / "tests" / "host_gaps.py"), str(series)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    for text in ("in a flood", "after a flood (the 1000 ms after its end)", "between floods"):
        assert f"H2 Status gap (consecutive @status lines); {text}." in r.stdout
    assert "all 1 runs under the flood" in r.stdout and " load" not in r.stdout


def test_events_lateness_is_the_bridges_own_figure(tmp_path):
    # Ticks of 10 ms; delays (arrival minus tick * tickMs) of 0, 2, 620, 30, 100 and 7000 ms.
    launcher = [(0, events(1, 5)),                       # before the first status line: no lateness
                (1, STATUS % 1),
                (100, events(2, 10)), (202, events(3, 20)), (1020, events(4, 40)),
                (1030, '@events {"v":1,"ms":5,"e":[]}'),  # no entries: nothing
                (1040, "@events not json"),
                (2030, events(6, 200)), (62_000, events(7, 6190)), (100_000, events(8, 9300))]
    telemetry = [(0, 1, 1, 0), (150_000, 1, 2, 150_000)]
    run_dir = write_host_files(small_run().write(tmp_path / "run1"), telemetry, launcher, stop_ms=200_000)
    g = hg.load_gaps(run_dir)
    # At 62000 ms the smallest delay of the last 60 s is 30 (the line at 2030), at 100000 ms it is
    # 100 (the line at 62000).
    assert values(g, "H4") == [0, 2, 620, 30, 70, 6900]
    assert (g.facts["@events lines with entries"], g.facts["of those before the first @status"],
            g.facts["launcher lines not understood"]) == (7, 1, 1)

    mine, theirs = collections.deque(), collections.deque()
    base = (START_NS + OFFSET) / 1e6
    for at, tick in ((100, 10), (202, 20), (1020, 40), (2030, 200), (62_000, 6190), (100_000, 9300)):
        now_ms = base + at
        late = hg.lateness(mine, now_ms, now_ms - tick * 10)
        said = bridge.late_ms(theirs, now_ms, now_ms - tick * 10)
        assert said == (late if late > bridge.LATE_AFTER_MS else None)
    assert mine == theirs and hg.LATE_BASE_WINDOW_MS == bridge.LATE_BASE_WINDOW_MS


def test_series_tool_lists_runs_and_writes_both_files(tmp_path):
    write_host_files(small_run().write(tmp_path / "run1"), TELEMETRY, LAUNCHER)
    write_host_files(small_run().write(tmp_path / "run2"), TELEMETRY, LAUNCHER, cut_stamps=2)
    bad = small_run()
    bad.trace.append("INCOMPLETE")
    write_host_files(bad.write(tmp_path / "run3"), TELEMETRY, LAUNCHER)
    r = subprocess.run([sys.executable, str(ROOT / "tests" / "host_gaps.py"), str(tmp_path)],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    assert "host-gaps: 3 run(s), 1 in the figures" in r.stdout
    assert "host-gaps NOT CHECKED run 2: telemetry.txt has 7 lines, telemetry.stamps has 5" in r.stdout
    assert "run3: REFUSED, in no figure" in r.stdout
    assert "run1: 2 connection(s); H1 largest 25.0 ms, above 250/500/1000: 0/0/0; H2 largest 300.0 ms, " \
           "above 250/500/1000: 1/0/0; H3 largest 249.5 ms, above 250/500/1000: 0/0/0" in r.stdout
    assert (tmp_path / "host-gaps.txt").read_text() == r.stdout
    md = (tmp_path / "host-gaps.md").read_text()
    assert "| run1 | 2 | 15.0 | 300.0 | 300.0 | 300.0 | 1 | 0 | 0 |" in md
    assert "| all 1 runs | 4 | 20.0 | 25.0 | 25.0 | 25.0 | 0 | 0 | 0 |" in md
    assert mr.verdict_of(tmp_path / "run2", 10000)[0] == "VALID"     # the other report's verdict stays

    loaded = tmp_path / "loaded"
    write_host_files(write_loaded(loaded_run(), loaded / "run1"), TELEMETRY, LAUNCHER)
    r = subprocess.run([sys.executable, str(ROOT / "tests" / "host_gaps.py"), str(loaded)],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    for text in ("in a load", "after a load (the 1000 ms after its end)", "between loads"):
        assert f"H2 Status gap (consecutive @status lines); {text}." in r.stdout
    assert subprocess.run([sys.executable, str(ROOT / "tests" / "host_gaps.py")], capture_output=True).returncode == 2
