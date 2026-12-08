import Steadyhand

/-!
# Trace checker

Reads a trace on standard input, in the format of `Steadyhand/TraceFormat.lean`, and runs
the Lean model over the recorded inputs. Every recorded state and output must equal what
the model computes. Used on the logs the supervisor writes on the QNX target, so the
running C++ process is compared with the model on the inputs it really received.

Usage: `lake exe tracecheck < run.trace`. Exits 1 at the first difference.

A log that says it is incomplete is rejected: the supervisor ends a step log that filled
during the run with a line `INCOMPLETE`, and such a file is not evidence for the run.

What this does not show: that the log is complete or correctly ordered. The supervisor
writes the log itself, and a log that silently lost lines is still not detected here.
-/

open Steadyhand Steadyhand.TraceFormat

partial def loop (inp : IO.FS.Stream) (s : State) (lineNo steps traces : Nat) : IO UInt32 := do
  let line ← inp.getLine
  if line.isEmpty then
    IO.println s!"{steps} steps in {traces} traces agree with the Lean model"
    return (if steps == 0 then 1 else 0)
  let text := line.trimAsciiEnd.toString
  if text == "R" then
    return ← loop inp State.init (lineNo + 1) steps (traces + 1)
  if text == "INCOMPLETE" then
    IO.eprintln s!"INCOMPLETE at line {lineNo}: the step log filled during the run; {steps} steps before the marker are not evidence"
    return 1
  let fields := text.splitOn " "
  match fields with
  | k :: a :: b :: c :: rest =>
    match k.toNat?, a.toNat?, b.toNat?, c.toNat? with
    | some k, some a, some b, some c =>
      match parseInput k a b c with
      | some input =>
        let r := step s input
        let got := s!"{stateStr r.1} {outputStr r.2}"
        let want := " ".intercalate rest
        if got == want then
          loop inp r.1 (lineNo + 1) (steps + 1) traces
        else
          IO.eprintln s!"MISMATCH at line {lineNo}\n  input:    {inputStr input}\n  recorded: {want}\n  model:    {got}"
          return 1
      | none =>
        IO.eprintln s!"line {lineNo}: unknown input kind {k}"
        return 1
    | _, _, _, _ =>
      IO.eprintln s!"line {lineNo}: input fields are not numbers"
      return 1
  | _ =>
    IO.eprintln s!"line {lineNo}: too few fields"
    return 1

def main : IO UInt32 := do
  loop (← IO.getStdin) State.init 1 0 0
