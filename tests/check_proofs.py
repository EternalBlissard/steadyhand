#!/usr/bin/env python3
"""Proof audit: the Lean sources build, use no `sorry`, and the property theorems rest on
Lean's three standard axioms at most.

    tests/check_proofs.py

Run from anywhere; works on the `lean/` directory next to `tests/`. Four checks, in order.
A failed pin or a failed build stops there; after that every finding is reported:

1. Pin. `lean/lean-toolchain` is one exact `leanprover/lean4:v...` version and
   `lean/lakefile.toml` declares no dependency (`[[require]]`); there is no `lakefile.lean`.
2. Build. `lake build` exits 0 and prints no "declaration uses `sorry`" warning (lake
   repeats the warning for a module that is already built).
3. Sources. No `sorry` token outside comments and strings in `lean/*.lean` and
   `lean/Steadyhand/*.lean`. This covers the files `lake build` does not build by default
   (the trace executables and the audit file).
4. Axioms. `lake env lean Audit.lean` prints one `#print axioms` answer per audited theorem.
   The audited theorems are the `#print axioms` lines of `lean/Audit.lean`, nowhere else.
   A theorem with no answer fails. An axiom other than `propext`, `Classical.choice` and
   `Quot.sound` fails by name: `sorryAx` (a `sorry` somewhere under the theorem),
   `Lean.ofReduceBool` and `Lean.trustCompiler` (`native_decide`), or a user `axiom`.

Prints one line per audited theorem and a last line `proofs     PASS` or
`proofs     FAIL: <reason>`. Exit status 0 on PASS, 1 on a finding, 2 if a tool or file is
missing.
"""
import re
import subprocess
import sys
from pathlib import Path

LEAN_DIR = Path(__file__).resolve().parent.parent / "lean"
ALLOWED_AXIOMS = ("propext", "Classical.choice", "Quot.sound")

TOOLCHAIN = re.compile(r"leanprover/lean4:v\d+\.\d+\.\d+(-[A-Za-z0-9.]+)?")
REQUIRE = re.compile(r"^\s*\[\[\s*require\s*\]\]", re.M)
SORRY_WARNING = re.compile(r"declaration uses [`']sorry[`']")  # backticks since Lean 4.2x
SORRY_TOKEN = re.compile(r"(?<![A-Za-z0-9_'.])sorry(?![A-Za-z0-9_'])")
AUDIT_LINE = re.compile(r"^#print\s+axioms\s+(\S+)\s*$", re.M)
NO_AXIOMS = re.compile(r"'([^']+)' does not depend on any axioms")
SOME_AXIOMS = re.compile(r"'([^']+)' depends on axioms:\s*\[([^\]]*)\]")


def pin_findings(toolchain_text, lakefile_text):
    """Findings about the toolchain pin and the dependency list."""
    findings = []
    pin = toolchain_text.strip()
    if not TOOLCHAIN.fullmatch(pin):
        findings.append(f"lean-toolchain is not an exact leanprover/lean4:v... version: '{pin}'")
    if REQUIRE.search(lakefile_text):
        findings.append("lakefile.toml declares a dependency ([[require]])")
    return findings


def strip_comments(text):
    """Lean source with comments and string literals blanked; line structure is kept."""
    out, i, depth, n = [], 0, 0, len(text)
    while i < n:
        two = text[i:i + 2]
        if two == "/-":
            depth += 1
            i += 2
        elif depth and two == "-/":
            depth -= 1
            i += 2
        elif depth:
            if text[i] == "\n":
                out.append("\n")
            i += 1
        elif two == "--":
            while i < n and text[i] != "\n":
                i += 1
        elif text[i] == '"':
            i += 1
            while i < n and text[i] != '"':
                if text[i] == "\n":
                    out.append("\n")
                i += 2 if text[i] == "\\" else 1
            i += 1
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def sorry_lines(text):
    """1-based numbers of the lines that use `sorry` outside comments and strings."""
    return [n for n, line in enumerate(strip_comments(text).splitlines(), 1)
            if SORRY_TOKEN.search(line)]


def audited_names(audit_source):
    """Theorem names of the `#print axioms` lines of the audit file, in order."""
    return AUDIT_LINE.findall(strip_comments(audit_source))


def parse_axioms(output):
    """Map theorem name -> list of axiom names, from `#print axioms` output."""
    found = {name: [] for name in NO_AXIOMS.findall(output)}
    for name, axioms in SOME_AXIOMS.findall(output):
        found[name] = [a.strip() for a in axioms.split(",") if a.strip()]
    return found


def axiom_report(names, output):
    """One report line per audited theorem, and the findings."""
    found = parse_axioms(output)
    lines, findings = [], []
    if not names:
        findings.append("the audit file lists no theorem")
    for name in names:
        if name not in found:
            lines.append(f"proofs     {name}: MISSING from the audit output")
            findings.append(f"{name} is missing from the audit output")
            continue
        axioms = found[name]
        foreign = [a for a in axioms if a not in ALLOWED_AXIOMS]
        shown = ", ".join(axioms) if axioms else "no axioms"
        lines.append(f"proofs     {name}: {shown}" + (" FOREIGN" if foreign else ""))
        if foreign:
            findings.append(f"{name} depends on {', '.join(foreign)}")
    return lines, findings


def run(cmd):
    done = subprocess.run(cmd, cwd=LEAN_DIR, capture_output=True, text=True)
    return done.returncode, done.stdout + done.stderr


def fail(findings, detail=""):
    if detail.strip():
        print(detail.strip())
    print("proofs     FAIL: " + "; ".join(findings))
    return 1


def main():
    try:
        findings = pin_findings((LEAN_DIR / "lean-toolchain").read_text(),
                                (LEAN_DIR / "lakefile.toml").read_text())
        if (LEAN_DIR / "lakefile.lean").exists():
            findings.append("lakefile.lean present; dependencies are audited in lakefile.toml only")
        if findings:
            return fail(findings)

        status, output = run(["lake", "build"])
        if status != 0:
            return fail([f"lake build exited {status}"], output)
        if SORRY_WARNING.search(output):
            findings.append("lake build reports a declaration that uses 'sorry'")
            print("\n".join(l for l in output.splitlines() if SORRY_WARNING.search(l)))

        sources = sorted(LEAN_DIR.glob("*.lean")) + sorted((LEAN_DIR / "Steadyhand").glob("*.lean"))
        for path in sources:
            hits = sorry_lines(path.read_text())
            if hits:
                where = ", ".join(str(n) for n in hits)
                findings.append(f"sorry in {path.relative_to(LEAN_DIR)} line {where}")

        names = audited_names((LEAN_DIR / "Audit.lean").read_text())
        status, output = run(["lake", "env", "lean", "Audit.lean"])
    except OSError as e:
        print(f"proofs     FAIL: {e}")
        return 2
    lines, axiom_findings = axiom_report(names, output)
    findings += axiom_findings
    print("\n".join(lines))
    if status != 0:
        findings.append(f"lean Audit.lean exited {status}")
    if findings:
        return fail(findings, output if status != 0 else "")
    print("proofs     PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
