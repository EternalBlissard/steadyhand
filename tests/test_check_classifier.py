"""check_classifier.py on generated `.windows` files: every rule, without QNX."""
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent / "check_classifier.py"
RATE = 2048


def b(k):
    return (k * RATE * 50) // 1000


def w(last, seq=None, source_offset=0, age=900, cls=1, gesture=None):
    """A well-formed W row for the window that ends at hop `last`; flat when seq is None.
    The gesture is the class unless one is given."""
    first = last - 3
    row = ["W", first, last, b(first - 1), b(last) - b(first - 1), b(first - 1) - source_offset]
    if seq is None:
        return row + ["flat", "-", "-", "-", age, "-"]
    return row + ["sent", cls, 30000, seq, age, cls if gesture is None else gesture]


def held(*pairs):
    """An open and one sent window per (class, gesture) pair, from hop 4 on."""
    return [["O", 0, 1]] + [w(4 + i, i + 1, cls=c, gesture=g) for i, (c, g) in enumerate(pairs)]


def good():
    """Open inside hop 4; windows from hop 8; a segment start at hop 21; an overrun at hop 60."""
    rows = [["O", b(4) - 30, 111]]
    seq = 0
    for last in range(8, 21):
        seq += 1
        rows.append(w(last, seq))
    rows.append(["G", 21, "segment"])
    for last in range(24, 40):
        seq += 1
        rows.append(w(last, seq))
    rows.append(["G", 60, "overrun"])
    rows.append(["O", b(61) + 5, 222])
    for last in range(66, 72):
        seq += 1
        rows.append(w(last, seq))
    return rows


def text(rows):
    return "".join(" ".join(str(x) for x in r) + "\n" for r in rows)


def run(tmp_path, rows, *flags, sent=None, raw=None):
    path = tmp_path / "x.producer.1.windows"
    path.write_text(text(rows) if raw is None else raw)
    args = list(flags)
    if sent is not None:
        sent_path = tmp_path / "x.producer.1.sent"
        sent_path.write_text("".join(f"S {s}\nA {s} run 1 1\n" for s in sent))
        args += ["--sent", str(sent_path)]
    r = subprocess.run([sys.executable, str(SCRIPT), *args, str(path)], capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def sent_seqs(rows):
    return [r[9] for r in rows if r[0] == "W" and r[6] == "sent"]


def test_good_file(tmp_path):
    rows = good()
    code, out = run(tmp_path, rows, "--min-overruns", "1", "--min-segments", "1", sent=sent_seqs(rows))
    assert code == 0 and out.startswith("windows OK") and "35 sent, 0 flat" in out and "hops 5..71" in out, out
    assert "2 open(s), 1 overrun gap(s), 1 segment start(s), 0 held" in out and "sends match" in out, out


def test_window_spanning_a_segment_start(tmp_path):
    rows = good()
    at = rows.index(["G", 21, "segment"])
    rows[at + 1:at + 1] = [w(23, 99)]  # hops 20..23 cross the start at 21
    code, out = run(tmp_path, rows)
    assert code == 1 and "spans the `G` hop 21" in out, out


def test_window_too_early_after_a_segment_start(tmp_path):
    rows = good()
    at = rows.index(["G", 21, "segment"])
    del rows[at + 1]  # the first window now starts at hop 22: four hops without a window
    code, out = run(tmp_path, rows)
    assert code == 1 and "first window after the segment start at hop 21 starts at hop 22" in out, out


def test_segment_start_not_contiguous_with_the_window_before(tmp_path):
    rows = good()
    at = rows.index(["G", 21, "segment"])
    del rows[at - 1]  # the window that ended at hop 20
    for r in rows[at:]:
        if r[0] == "W":
            r[9] -= 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "ended at hop 19" in out and "not contiguous" in out, out


def test_first_window_before_open_head(tmp_path):
    rows = good()
    rows[0][1] = b(4) + 1  # the head was already past the start of hop 5
    code, out = run(tmp_path, rows)
    assert code == 1 and "before the head at the open" in out, out


def test_window_before_the_head_of_a_reopen(tmp_path):
    rows = good()
    at = next(i for i, r in enumerate(rows) if r[0] == "O" and i > 0)
    rows[at][1] = b(63) + 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "before the head at the open" in out, out


def test_non_contiguous_hops(tmp_path):
    rows = good()
    del rows[5]
    for r in rows[5:]:
        if r[0] == "W":
            r[9] -= 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "hops are not contiguous" in out, out


def test_window_of_five_hops(tmp_path):
    rows = good()
    rows[3][2] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "not four contiguous hops" in out, out


def test_first_sample_and_length_off_the_schedule(tmp_path):
    rows = good()
    rows[3][3] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "firstSample" in out, out
    rows = good()
    rows[3][4] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "samples, expected" in out, out


def test_overrun_without_a_reopen(tmp_path):
    rows = good()
    at = next(i for i, r in enumerate(rows) if r[0] == "O" and i > 0)
    del rows[at]
    code, out = run(tmp_path, rows)
    assert code == 1 and "not followed by an `O`" in out, out


def test_overrun_as_the_last_line_is_accepted(tmp_path):
    rows = good()
    at = rows.index(["G", 60, "overrun"])
    code, out = run(tmp_path, rows[:at + 1])  # killed between the G line and the reopen
    assert code == 0, out


def test_window_at_the_overrun_hop(tmp_path):
    rows = good()
    at = next(i for i, r in enumerate(rows) if r[0] == "O" and i > 0)
    rows[at][1] = b(56)
    rows[at + 1:at + 1] = [w(63, 30)]  # hops 60..63: the dropped hop is in it
    for r in rows[at + 2:]:
        r[9] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "spans the `G` hop 60" in out, out


def test_seq_hole_and_repeat(tmp_path):
    rows = good()
    rows[4][9] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "seq 5, expected 4" in out, out


def test_flat_line_with_a_seq(tmp_path):
    rows = [["O", 0, 1], w(4, 1), w(5), w(6, 2)]
    rows[2][9] = 2
    code, out = run(tmp_path, rows, "--flat-range", f"{b(1)}:{b(5)}")
    assert code == 1 and "`flat` line carries" in out, out


def test_flat_only_inside_a_flat_range(tmp_path):
    rows = [["O", 0, 1], w(4, 1), w(5), w(6), w(7, 2)]
    code, out = run(tmp_path, rows, "--flat-range", f"{b(1)}:{b(6)}")
    assert code == 0 and "2 sent, 2 flat" in out, out
    code, out = run(tmp_path, rows)  # no range given: no flat line is accepted
    assert code == 1 and "not inside a flat range" in out, out
    code, out = run(tmp_path, rows, "--flat-range", f"{b(1)}:{b(5)}")  # the window ending at hop 6 leaves it
    assert code == 1 and "not inside a flat range" in out, out
    # Two ranges side by side: a window over both is not inside one of them.
    code, out = run(tmp_path, rows, "--flat-range", f"{b(1)}:{b(4)}", "--flat-range", f"{b(4)}:{b(6)}")
    assert code == 1 and "not inside a flat range" in out, out


def test_flat_windows_named_by_hops(tmp_path):
    # Windows of hops 1..4 (sent), 2..5 and 3..6 (flat), 4..7 (sent): the flat ones by hop number.
    rows = [["O", 0, 1], w(4, 1), w(5), w(6), w(7, 2)]
    code, out = run(tmp_path, rows, "--flat-hops", "2:6")
    assert code == 0 and "2 sent, 2 flat" in out, out
    code, out = run(tmp_path, rows, "--flat-hops", "2:5")  # the window of hops 3..6 leaves it
    assert code == 1 and "not inside a flat range" in out, out
    code, out = run(tmp_path, rows, "--flat-hops", "1:6")  # the sent window of hops 1..4 is inside
    assert code == 1 and "lies inside a flat range and was sent" in out, out
    code, out = run(tmp_path, rows, "--flat-hops", "2")
    assert code == 2 and "need A:B" in out, out


def test_window_inside_a_flat_range_was_sent(tmp_path):
    rows = [["O", 0, 1], w(4, 1), w(5, 2), w(6), w(7, 3)]
    code, out = run(tmp_path, rows, "--flat-range", f"{b(1)}:{b(6)}")
    assert code == 1 and "lies inside a flat range and was sent" in out, out


def test_sent_record_must_match(tmp_path):
    rows = good()
    seqs = sent_seqs(rows)
    code, out = run(tmp_path, rows, sent=seqs[:-1])  # killed between the W line and the S line
    assert code == 0, out
    code, out = run(tmp_path, rows, sent=seqs[:-2])
    assert code == 1 and "not the same sends" in out, out
    code, out = run(tmp_path, rows, sent=seqs + [seqs[-1] + 1])  # a send no window stands for
    assert code == 1 and "not the same sends" in out, out


def test_minimum_counts(tmp_path):
    code, out = run(tmp_path, good(), "--min-overruns", "2")
    assert code == 1 and "1 overrun gap(s), at least 2 expected" in out, out
    code, out = run(tmp_path, good(), "--min-segments", "2")
    assert code == 1 and "1 segment start(s), at least 2 expected" in out, out


def test_hold_is_replayed(tmp_path):
    # Wrist before any gesture sends rest; mid-grip it sends the grip; the newest gesture is held.
    code, out = run(tmp_path, held((5, 0), (2, 2), (5, 2), (5, 2), (2, 2), (3, 3), (5, 3)), "--min-held", "4")
    assert code == 0 and "7 sent" in out and "4 held" in out, out
    # A gap, a reopen and a flat window leave the memory as it is.
    rows = [["O", 0, 1], w(4, 1, cls=2), w(5), w(6, 2, cls=5, gesture=2), ["G", 20, "overrun"], ["O", b(21), 2],
            w(25, 3, cls=5, gesture=2), ["G", 26, "segment"], w(29, 4, cls=5, gesture=2)]
    code, out = run(tmp_path, rows, "--flat-range", f"{b(1)}:{b(5)}")
    assert code == 0 and "3 held" in out, out


def test_wrist_class_sent_as_itself(tmp_path):
    code, out = run(tmp_path, held((2, 2), (5, 5)))
    assert code == 1 and "line 3: class 5 was sent as gesture 5, expected 2" in out, out


def test_held_gesture_skips_an_intervening_rest(tmp_path):
    code, out = run(tmp_path, held((2, 2), (0, 0), (5, 2)))
    assert code == 1 and "line 4: class 5 was sent as gesture 2, expected 0" in out, out
    code, out = run(tmp_path, held((2, 2), (0, 0), (5, 0)))
    assert code == 0 and "1 held" in out, out


def test_class_above_wrist_is_passed_through_and_not_remembered(tmp_path):
    code, out = run(tmp_path, held((2, 2), (6, 6), (5, 2), (7, 7)))
    assert code == 0 and "1 held" in out, out
    code, out = run(tmp_path, held((2, 2), (6, 6), (5, 6)))
    assert code == 1 and "class 5 was sent as gesture 6, expected 2" in out, out
    code, out = run(tmp_path, held((2, 2), (6, 2)))
    assert code == 1 and "class 6 was sent as gesture 2, expected 6" in out, out


def test_finger_class_sent_as_another(tmp_path):
    code, out = run(tmp_path, held((2, 3)))
    assert code == 1 and "class 2 was sent as gesture 3, expected 2" in out, out


def test_min_held_not_met(tmp_path):
    code, out = run(tmp_path, held((2, 2), (5, 2)), "--min-held", "2")
    assert code == 1 and "1 held window(s) (class 5), at least 2 expected" in out, out
    code, out = run(tmp_path, good(), "--min-held", "1")
    assert code == 1 and "0 held window(s)" in out, out


def test_line_without_the_gesture_column(tmp_path):
    rows = good()
    del rows[3][11]
    code, out = run(tmp_path, rows)
    assert code == 1 and "line 4" in out and "`gesture`, is missing" in out, out
    rows = [["O", 0, 1], w(4, 1), w(5)]
    rows[2][11] = 0
    code, out = run(tmp_path, rows, "--flat-range", f"{b(1)}:{b(5)}")
    assert code == 1 and "`flat` line carries" in out, out


def test_first_line_must_be_an_open(tmp_path):
    code, out = run(tmp_path, good()[1:])
    assert code == 1 and "first line is not an `O`" in out, out


def test_cut_last_line_is_ignored_and_garbage_is_not(tmp_path):
    code, out = run(tmp_path, None, raw=text(good()) + "W 69 72 70")
    assert code == 0 and "35 sent" in out, out
    code, out = run(tmp_path, None, raw=text(good()) + "W 69 72 70\n")
    assert code == 1 and "cannot read" in out, out
