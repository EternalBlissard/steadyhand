"""check_ticks.py on small hand-written files: the spacing rule, without QNX."""
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent / "check_ticks.py"


def line(kind):
    return " ".join([str(kind)] + ["0"] * 27)


def write(tmp_path, rows, name="run"):
    """rows: 'R', 'INCOMPLETE' or (kind, microseconds)."""
    trace, times = [], []
    for row in rows:
        if isinstance(row, str):
            trace.append(row)
            times.append(row)
        else:
            trace.append(line(row[0]))
            times.append(f"{row[1]} {7 if row[0] == 3 else -1}")
    (tmp_path / f"{name}.trace").write_text("\n".join(trace) + "\n")
    (tmp_path / f"{name}.times").write_text("\n".join(times) + "\n")


def run(tmp_path, *flags, name="run"):
    r = subprocess.run([sys.executable, str(SCRIPT), *flags, str(tmp_path), name],
                       capture_output=True, text=True)
    return r.returncode, r.stdout.strip()


def test_spacing_is_between_ticks_only(tmp_path):
    # Force and command lines between the ticks do not count.
    write(tmp_path, ["R", (3, 0), (0, 10_000), (1, 12_000), (3, 15_000), (0, 20_500), (0, 30_000)])
    code, out = run(tmp_path)
    assert code == 0
    assert out == "ticks: 3, spacing largest 10.500 ms, 99th percentile 10.500 ms (no limit)"


def test_limit_passes_at_the_limit_and_fails_above(tmp_path):
    write(tmp_path, ["R", (0, 0), (0, 10_000), (0, 30_000), (0, 40_000)])
    code, out = run(tmp_path, "--max-ms", "20")
    assert code == 0 and out.endswith("limit 20 ms: ok") and "largest 20.000 ms" in out
    code, out = run(tmp_path, "--max-ms", "19.9")
    assert code == 1 and out.endswith("limit 19.9 ms: FAIL")


def test_no_spacing_across_a_run_start(tmp_path):
    # 500 ms without a run between the two runs is not a late tick.
    write(tmp_path, ["R", (0, 0), (0, 10_000), "R", (3, 510_000), (0, 520_000), (0, 531_000)])
    code, out = run(tmp_path, "--max-ms", "20")
    assert code == 0
    assert out.startswith("ticks: 4, spacing largest 11.000 ms")


def test_percentile_is_below_a_single_outlier(tmp_path):
    rows = ["R"] + [(0, i * 10_000) for i in range(200)] + [(0, 199 * 10_000 + 35_000)]
    write(tmp_path, rows)
    code, out = run(tmp_path, "--max-ms", "20")
    assert code == 1
    assert "ticks: 201, spacing largest 35.000 ms, 99th percentile 10.000 ms" in out


def test_too_few_ticks(tmp_path):
    write(tmp_path, ["R", (3, 0), (0, 10_000)])
    assert run(tmp_path) == (0, "ticks: 1 tick(s), no spacing to measure")
    code, out = run(tmp_path, "--max-ms", "20")
    assert code == 1 and out.endswith("FAIL")


def test_incomplete_log_is_refused(tmp_path):
    write(tmp_path, ["R", (0, 0), (0, 10_000), "INCOMPLETE"])
    code, out = run(tmp_path)
    assert code == 1 and "INCOMPLETE" in out


def test_files_of_different_length_are_refused(tmp_path):
    write(tmp_path, ["R", (0, 0), (0, 10_000)])
    with (tmp_path / "run.times").open("a") as f:
        f.write("20000 -1\n")
    code, out = run(tmp_path)
    assert code == 1 and "lines" in out


def test_missing_file(tmp_path):
    code, out = run(tmp_path)
    assert code == 2 and out.startswith("ticks FAIL")
