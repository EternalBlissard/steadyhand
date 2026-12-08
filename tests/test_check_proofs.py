"""check_proofs.py on canned text: the pin rule, the sorry scan and the axiom parser. No Lean."""
import importlib.util
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent / "check_proofs.py"
spec = importlib.util.spec_from_file_location("check_proofs", SCRIPT)
cp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cp)

NAMES = ["Steadyhand.force_cap", "Steadyhand.crossing_tick", "Steadyhand.reachable_fresh"]

CLEAN = """\
'Steadyhand.force_cap' does not depend on any axioms
'Steadyhand.crossing_tick' depends on axioms: [propext]
'Steadyhand.reachable_fresh' depends on axioms: [propext,
 Classical.choice,
 Quot.sound]
"""

TOOLCHAIN = "leanprover/lean4:v4.29.1\n"
LAKEFILE = 'name = "steadyhand"\n\n[[lean_lib]]\nname = "Steadyhand"\n'


def test_clean_output_passes():
    lines, findings = cp.axiom_report(NAMES, CLEAN)
    assert findings == []
    assert lines == [
        "proofs     Steadyhand.force_cap: no axioms",
        "proofs     Steadyhand.crossing_tick: propext",
        "proofs     Steadyhand.reachable_fresh: propext, Classical.choice, Quot.sound",
    ]


def test_sorry_axiom_fails_by_name():
    out = CLEAN.replace("does not depend on any axioms", "depends on axioms: [sorryAx]")
    lines, findings = cp.axiom_report(NAMES, out)
    assert findings == ["Steadyhand.force_cap depends on sorryAx"]
    assert lines[0].endswith("FOREIGN")


def test_native_decide_axioms_fail():
    out = CLEAN.replace("[propext]", "[propext, Lean.ofReduceBool, Lean.trustCompiler]")
    _, findings = cp.axiom_report(NAMES, out)
    assert findings == ["Steadyhand.crossing_tick depends on Lean.ofReduceBool, Lean.trustCompiler"]


def test_user_axiom_fails():
    out = CLEAN.replace("[propext]", "[propext, Steadyhand.foo]")
    _, findings = cp.axiom_report(NAMES, out)
    assert findings == ["Steadyhand.crossing_tick depends on Steadyhand.foo"]


def test_missing_theorem_fails():
    out = "\n".join(l for l in CLEAN.splitlines() if "force_cap" not in l)
    lines, findings = cp.axiom_report(NAMES, out)
    assert findings == ["Steadyhand.force_cap is missing from the audit output"]
    assert "MISSING" in lines[0]


def test_empty_audit_list_fails():
    _, findings = cp.axiom_report([], CLEAN)
    assert findings == ["the audit file lists no theorem"]


def test_audited_names_come_from_the_audit_file():
    src = "import Steadyhand\n/-! #print axioms Not.this -/\n-- #print axioms Nor.this\n" \
          "#print axioms Steadyhand.force_cap\n#print axioms Steadyhand.crossing_tick\n"
    assert cp.audited_names(src) == ["Steadyhand.force_cap", "Steadyhand.crossing_tick"]


def test_pin_accepts_exact_version_without_dependencies():
    assert cp.pin_findings(TOOLCHAIN, LAKEFILE) == []


def test_require_in_lakefile_fails():
    text = LAKEFILE + '\n[[require]]\nname = "mathlib"\nscope = "leanprover-community"\n'
    findings = cp.pin_findings(TOOLCHAIN, text)
    assert len(findings) == 1 and "[[require]]" in findings[0]


def test_loose_toolchain_fails():
    for text in ("leanprover/lean4:stable\n", "leanprover/lean4:nightly\n", "", "lean4\n"):
        assert len(cp.pin_findings(text, LAKEFILE)) == 1, text


def test_sorry_scan_ignores_comments_and_strings():
    src = ("/- sorry /- nested sorry -/ still sorry -/\n"
           "-- sorry\n"
           'def s : String := "sorry"\n'
           "theorem sorry_free : True := trivial\n"
           "theorem a : True := by\n"
           "  sorry\n"
           "theorem b : True := sorry -- tail\n")
    assert cp.sorry_lines(src) == [6, 7]


def test_sorry_warning_matches_both_quote_styles():
    assert cp.SORRY_WARNING.search("warning: Steadyhand/Proofs.lean:26:8: declaration uses `sorry`")
    assert cp.SORRY_WARNING.search("warning: A.lean:1:8: declaration uses 'sorry'")
    assert not cp.SORRY_WARNING.search("Build completed successfully (7 jobs).")
