"""check_emg_hops.py on generated `.hops` files: every rule, without QNX."""
import os
import subprocess
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "ml"))

from emg_format import write_emg  # noqa: E402

SCRIPT = Path(__file__).resolve().parent / "check_emg_hops.py"
RATE = 2048
LENGTH = 7680
JOINS = (2560, 5120)


def b(k):
    return (k * RATE * 50) // 1000


def hop_lines(first_hop, count, overruns=0, source_offset=0, ns0=10**9):
    """Well-formed H rows for `count` consecutive hops. source = firstSample - source_offset."""
    rows = []
    for k in range(first_hop, first_hop + count):
        source = (b(k - 1) - source_offset) % LENGTH
        flags = 1 if source in (0,) + JOINS else 0
        rows.append(["H", k, b(k - 1), b(k) - b(k - 1), source, flags, overruns, ns0 + k * 50_000_000, 1])
    return rows


def info(rows, open_head, total=None, rate=RATE):
    last = [r for r in rows if r[0] == "H"][-1]
    return ["I", last[2] + last[3] + 7, open_head, last[6] if total is None else total, 0, rate, 8, 5e-4]


def good(first_hop=5, count=12):
    """A reader that opened inside hop first_hop - 1."""
    open_head = b(first_hop - 1) - 30
    rows = hop_lines(first_hop, count)
    return [["O", open_head, 123]] + rows + [info(rows, open_head)]


def run(tmp_path, rows, *flags):
    emg = tmp_path / "s.emg"
    write_emg(emg, np.zeros((LENGTH, 8), dtype=np.int16), RATE, 5e-4)
    joins = tmp_path / "s.joins"
    joins.write_text("".join(f"{j}\n" for j in JOINS))
    hops = tmp_path / "x.reader.1.hops"
    hops.write_text("".join(" ".join(str(x) for x in r) + "\n" for r in rows))
    r = subprocess.run([sys.executable, str(SCRIPT), "--emg", str(emg), "--joins", str(joins), *flags, str(hops)],
                       capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def test_good_file(tmp_path):
    code, out = run(tmp_path, good(), "--synthetic", "--hops", "12", "--no-overruns")
    assert code == 0 and out.startswith("hops OK") and "12 hops 5..16" in out and "0 gap(s)" in out, out


def test_open_exactly_on_a_boundary_gets_that_hop(tmp_path):
    rows = hop_lines(4, 6)
    code, out = run(tmp_path, [["O", b(3), 1]] + rows + [info(rows, b(3))])
    assert code == 0, out


def test_joins_and_wrap_are_followed(tmp_path):
    code, out = run(tmp_path, good(first_hop=3, count=90), "--synthetic")
    assert code == 0 and "3 segment start(s)" in out, out  # hops 26, 51 and 76


def test_gap_matched_by_overruns(tmp_path):
    rows = hop_lines(5, 6) + hop_lines(23, 12, overruns=12)
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)], "--min-gaps", "1")
    assert code == 0 and "1 gap(s) = 12 overrun(s)" in out, out


def test_gap_not_matched_by_overruns(tmp_path):
    rows = hop_lines(5, 6) + hop_lines(23, 12, overruns=11)
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)])
    assert code == 1 and "gap 12" in out and "rose by 11" in out, out


def test_gap_without_any_overrun_count(tmp_path):
    rows = hop_lines(5, 6) + hop_lines(12, 3)
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)])
    assert code == 1 and "gap 1" in out, out


def test_overruns_rise_without_a_gap(tmp_path):
    rows = hop_lines(5, 6) + hop_lines(11, 3, overruns=2)
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)])
    assert code == 1 and "rose by 2" in out, out


def test_min_gaps_requires_a_gap(tmp_path):
    code, out = run(tmp_path, good(), "--min-gaps", "1")
    assert code == 1 and "0 gap(s)" in out, out


def test_wrong_hop_length(tmp_path):
    rows = good()
    rows[3][3] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "samples, expected" in out, out


def test_first_sample_not_on_the_schedule(tmp_path):
    rows = good()
    rows[3][2] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "firstSample" in out, out


def test_first_hop_before_open_head(tmp_path):
    rows = hop_lines(4, 6)  # hop 4 was under way at the open: it starts before the head
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)])
    assert code == 1 and "starts at hop 5" in out, out


def test_first_hop_a_whole_hop_late(tmp_path):
    rows = hop_lines(6, 6)
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)])
    assert code == 1 and "starts at hop 5" in out, out


def test_first_read_already_overrun(tmp_path):
    rows = hop_lines(9, 6, overruns=4)
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)])
    assert code == 0 and "1 gap(s) = 4 overrun(s)" in out, out


def test_source_index_jumps(tmp_path):
    rows = good()
    rows[4][4] += 512
    code, out = run(tmp_path, rows)
    assert code == 1 and "sourceIndex" in out, out


def test_missing_segment_start_flag(tmp_path):
    rows = good(first_hop=20, count=10)  # hop 26 starts at the join at 2560
    flagged = [r for r in rows if r[0] == "H" and r[5] == 1]
    assert len(flagged) == 1 and flagged[0][1] == 26
    flagged[0][5] = 0
    code, out = run(tmp_path, rows)
    assert code == 1 and "kSegmentStart" in out, out


def test_segment_start_flag_where_none_belongs(tmp_path):
    rows = good()
    rows[5][5] = 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "kSegmentStart" in out, out


def test_rewind_restarts_the_source(tmp_path):
    open_head = b(4) - 30
    before = hop_lines(5, 7)                          # hops 5..11
    run_on = hop_lines(12, 4)                         # 12..15: the rewind waits for b(15) = 3 * 512
    after = hop_lines(16, 30, source_offset=b(15))    # hop 16 at source 0; join at 2560 is hop 41
    rows = before + [["W"]] + run_on + after
    code, out = run(tmp_path, [["O", open_head, 1]] + rows + [info(rows, open_head)], "--synthetic")
    assert code == 0 and "1 rewind(s)" in out and "2 segment start(s)" in out, out


def test_rewind_off_the_phase(tmp_path):
    open_head = b(4) - 30
    rows = hop_lines(5, 6) + [["W"]] + hop_lines(11, 1) + hop_lines(12, 10, source_offset=b(11))
    code, out = run(tmp_path, [["O", open_head, 1]] + rows + [info(rows, open_head)])
    assert code == 1 and "hop 12 at global sample 1126 has sourceIndex 0" in out and "modulo 512" in out, out


def test_source_shifted_by_one_sample(tmp_path):
    rows = good()
    rows[4][4] += 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "hop 8" in out and "sourceIndex" in out, out


def test_source_restart_without_a_rewind(tmp_path):
    open_head = b(4) - 30
    rows = hop_lines(5, 7) + hop_lines(12, 5, source_offset=b(11))
    code, out = run(tmp_path, [["O", open_head, 1]] + rows + [info(rows, open_head)])
    assert code == 1 and "sourceIndex 0" in out, out


def test_rewind_that_never_shows(tmp_path):
    open_head = b(4) - 30
    rows = hop_lines(5, 6) + [["W"]] + hop_lines(11, 12)
    code, out = run(tmp_path, [["O", open_head, 1]] + rows + [info(rows, open_head)])
    assert code == 1 and "after the rewind" in out, out


def test_data_mismatch_only_matters_for_synthetic(tmp_path):
    rows = good()
    rows[2][8] = 0
    assert run(tmp_path, rows)[0] == 0
    code, out = run(tmp_path, rows, "--synthetic")
    assert code == 1 and "synthetic pattern" in out, out


def test_completed_time_goes_back(tmp_path):
    rows = good()
    rows[4][7] = rows[3][7] - 1
    code, out = run(tmp_path, rows)
    assert code == 1 and "completedNs" in out, out


def test_killed_reader_and_truncated_file(tmp_path):
    rows = good()[:-1]
    code, out = run(tmp_path, rows + [["K"]])
    assert code == 0 and "reader killed" in out, out
    code, out = run(tmp_path, rows)
    assert code == 1 and "without an I or K line" in out, out


def test_info_line_disagrees(tmp_path):
    rows = good()
    rows[-1][2] += 1  # openHead
    code, out = run(tmp_path, rows)
    assert code == 1 and "openHead" in out, out
    rows = good()
    rows[-1][5] = 1000  # rate
    code, out = run(tmp_path, rows)
    assert code == 1 and "rate" in out, out


def test_hop_count_and_no_overruns_flags(tmp_path):
    code, out = run(tmp_path, good(), "--hops", "13")
    assert code == 1 and "12 hops, 13 expected" in out, out
    rows = hop_lines(5, 6) + hop_lines(23, 12, overruns=12)
    code, out = run(tmp_path, [["O", b(4) - 30, 1]] + rows + [info(rows, b(4) - 30)], "--no-overruns")
    assert code == 1 and "none expected" in out, out
