#!/usr/bin/env python3
"""Line and branch coverage of supervisor/step.cpp by a replay of the Lean traces.

    python3 tests/check_step_coverage.py [--trace build/trace.txt]
        [--binary build/coverage/trace_replay] [--allowed tests/step_coverage_allowed.txt]
        [--out build/coverage]

Runs the instrumented replay (`make coverage` builds it with `-O0 --coverage`) on the trace
file, asks `gcov` for the counts of `supervisor/step.cpp` and fails on any gap:

- a line `gcov` reports as executable that never ran;
- a branch outcome `gcov -b` reports that was never taken.

A gap is accepted only when exactly one entry of the allowed list names it (function and
source text, never a line number). An entry that names nothing, or more than one gap, fails
the check as well. The format of the list is described at its top.

What this measures: the host `g++` build at `-O0 --coverage`. The binary whose results are
compared with the model in `make trace` is the `-O2` one, and `make trace-qnx` replays the
same traces in the QNX guest; no coverage is measured for either of those two.

Each run gets a fresh directory under `--out` for the counts (`GCOV_PREFIX`), because
`.gcda` counts add up across runs. The replay's own output goes to `replay.out` there.

The replay keeps counts of its own (events, mode changes, input kinds, input kind per
mode, and the one branch outcome gcov has no record for: the saturating successor at
`counterMax`). A count of 0 there, or an unexpected mode change, is a gap here too.

Prints one line per gap and a closing line
`coverage: N lines, M branches, K allowed, G gaps`. Exit status 1 unless G is 0, the
allowed list has no problem, the replay printed "0 mismatches" and ended 0.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE = "supervisor/step.cpp"
KINDS = ("line", "switch-default", "throw")


def norm(text):
    return " ".join(text.split())


def short_name(demangled):
    """`steadyhand::(anonymous namespace)::tickModes(steadyhand::State const&)` -> `tickModes`."""
    head = demangled.split("(anonymous namespace)::")[-1]
    return head.split("(")[0].split("::")[-1]


def read_allowed(path):
    """Entries of the allowed list, and the problems found while reading it."""
    entries, problems = [], []
    for number, raw in enumerate(Path(path).read_text().splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        where = f"{Path(path).name} line {number}"
        head = line.split(" | ", 2)
        tail = head[2].rsplit(" | ", 1) if len(head) == 3 else []
        if len(tail) != 2:
            problems.append(f"{where}: expected `kind | function | source text | reason`")
            continue
        kind, function, text, reason = head[0].strip(), head[1].strip(), norm(tail[0]), tail[1].strip()
        if kind not in KINDS:
            problems.append(f"{where}: kind `{kind}` is not one of {', '.join(KINDS)}")
        elif not function or not text or not reason:
            problems.append(f"{where}: function, source text and reason must all be given")
        elif kind == "line" and not text.startswith("return"):
            problems.append(f"{where}: a `line` entry is allowed for a `return` only")
        elif kind == "switch-default" and not text.startswith("switch"):
            problems.append(f"{where}: a `switch-default` entry must name a `switch` line")
        else:
            entries.append({"kind": kind, "function": function, "text": text, "where": where})
    return entries, problems


def find_gaps(report, source_lines):
    """(executable lines, branch outcomes, gaps) of step.cpp in a gcov JSON report."""
    files = [f for f in report["files"] if f["file"].replace("\\", "/").endswith(SOURCE)]
    if len(files) != 1:
        raise SystemExit(f"coverage: gcov reports {len(files)} files named {SOURCE}, expected 1")
    names = {f["name"]: short_name(f["demangled_name"]) for f in files[0]["functions"]}
    lines = branches = 0
    gaps = []
    for entry in files[0]["lines"]:
        number = entry["line_number"]
        text = norm(source_lines[number - 1]) if number <= len(source_lines) else ""
        function = names.get(entry.get("function_name"), "?")
        lines += 1
        if entry["count"] == 0:
            gaps.append({"kind": "line", "function": function, "line": number, "text": text,
                         "say": f"line never ran: step.cpp:{number} {function}: {text}"})
        outcomes = entry.get("branches", [])
        branches += len(outcomes)
        for index, branch in enumerate(outcomes):
            if branch["count"] == 0:
                kind = "throw" if branch.get("throw") else "switch-default" \
                    if text.startswith("switch") else "branch"
                what = "exception edge" if kind == "throw" else "branch"
                gaps.append({"kind": kind, "function": function, "line": number, "text": text,
                             "say": f"{what} never taken ({index + 1} of {len(outcomes)}): "
                                    f"step.cpp:{number} {function}: {text}"})
    return lines, branches, gaps


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--trace", default=str(ROOT / "build" / "trace.txt"))
    ap.add_argument("--binary", default=str(ROOT / "build" / "coverage" / "trace_replay"))
    ap.add_argument("--allowed", default=str(ROOT / "tests" / "step_coverage_allowed.txt"))
    ap.add_argument("--out", default=str(ROOT / "build" / "coverage"))
    args = ap.parse_args()

    binary = Path(args.binary).resolve()
    notes = binary.parent / (binary.name + "-step.gcno")
    for needed in (binary, notes, Path(args.trace), Path(args.allowed)):
        if not needed.exists():
            print(f"coverage: {needed} is absent (run `make coverage`)", file=sys.stderr)
            return 1

    Path(args.out).mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=args.out)).resolve()
    env = dict(os.environ, GCOV_PREFIX=str(run), GCOV_PREFIX_STRIP="99")
    with open(args.trace, "rb") as trace, open(run / "replay.out", "wb") as out, \
            open(run / "replay.err", "wb") as err:
        replay = subprocess.run([str(binary)], stdin=trace, stdout=out, stderr=err, env=env)
    replay_out = (run / "replay.out").read_text(errors="replace")
    replay_err = (run / "replay.err").read_text(errors="replace")
    first = replay_out.splitlines()[0] if replay_out else ""
    if "0 mismatches" not in first:
        print("coverage: the replay on the coverage build did not print \"0 mismatches\":")
        print("  " + (replay_err.strip() or "no message").replace("\n", "\n  "))
        print(f"coverage: FAIL (replay output in {run})")
        return 1

    data = run / (binary.name + "-step.gcda")
    shutil.copy(notes, run / notes.name)
    gcov = subprocess.run(["gcov", "-b", "-c", "--json-format", "-t", "-o", str(run), str(data)],
                          cwd=ROOT, capture_output=True, text=True)
    if gcov.returncode != 0 or not gcov.stdout.strip():
        print(f"coverage: gcov failed: {gcov.stderr.strip()}")
        return 1
    (run / "step.gcov.json").write_text(gcov.stdout)
    source_lines = (ROOT / SOURCE).read_text().splitlines()
    lines, branches, gaps = find_gaps(json.loads(gcov.stdout), source_lines)

    entries, problems = read_allowed(args.allowed)
    allowed = 0
    for entry in entries:
        hits = [g for g in gaps if g["kind"] == entry["kind"] and
                g["function"] == entry["function"] and g["text"] == entry["text"]]
        if len(hits) == 1 and "allowed" not in hits[0]:
            hits[0]["allowed"] = True
            allowed += 1
        elif not hits:
            problems.append(f"{entry['where']}: allowed entry matches nothing: {entry['kind']} | "
                            f"{entry['function']} | {entry['text']}")
        else:
            problems.append(f"{entry['where']}: allowed entry matches {len(hits)} gaps or one "
                            f"that another entry already names; it must name exactly one: "
                            f"{entry['kind']} | {entry['function']} | {entry['text']}")
    open_gaps = [g["say"] for g in gaps if "allowed" not in g]
    for line in replay_out.splitlines()[1:]:
        if line.split()[-1:] == ["0"] or "UNEXPECTED" in line:
            open_gaps.append("count of the replay is 0 or unexpected: " + norm(line))

    print(f"replay on the coverage build (host g++, -O0 --coverage): 0 mismatches; "
          f"output in {run}")
    print("not measured: the -O2 host binary of `make trace`, the QNX binary of `make trace-qnx`")
    for gap in open_gaps:
        print("gap: " + gap)
    for problem in problems:
        print("allowed list: " + problem)
    if replay.returncode != 0:
        print(f"replay ended {replay.returncode}: {replay_err.strip()}")
    print(f"coverage: {lines} lines, {branches} branches, {allowed} allowed, {len(open_gaps)} gaps"
          + (f", {len(problems)} problems in the allowed list" if problems else ""))
    return 1 if open_gaps or problems or replay.returncode != 0 else 0


if __name__ == "__main__":
    sys.exit(main())
