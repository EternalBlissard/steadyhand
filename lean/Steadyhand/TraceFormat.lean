import Steadyhand.Step

/-!
# Trace line format

Shared by the trace generator (`TraceGen.lean`) and the trace checker (`TraceCheck.lean`).
One step per line:

    k a b c  <state>  <output>

Input:  k = 0 tick, 1 command (a = seq, b = gesture, c = confidence), 2 rejected,
        3 force (a = value), 4 replace session.
State:  mode origin ticksSinceValid validStreak pendingTarget releaseStreak holdTicks
        lastSeq target thumb index middle ring little lastForce startup
Output: thumb index middle ring little forceLimit reply event
`-1` stands for "none". State and output are the values after the step. A line holding
only `R` starts a new trace from the initial state.
-/

namespace Steadyhand.TraceFormat

open Steadyhand

def optNum : Option Nat → String
  | none => "-1"
  | some n => toString n

def modeNum : Mode → Nat
  | .active => 0 | .holdSafe => 1 | .relaxSafe => 2 | .recovering => 3

def originNum : Origin → Nat
  | .hold => 0 | .relax => 1

def replyNum : Reply → Nat
  | .none => 0 | .accepted => 1 | .pending => 2 | .rejected => 3

def eventNum : Option Event → String
  | none => "-1"
  | some .enteredHold => "0" | some .enteredRelax => "1" | some .holdTimeout => "2"
  | some .recoveryStarted => "3" | some .recoveryFailed => "4" | some .recovered => "5"
  | some .targetChanged => "6" | some .commandRejected => "7" | some .sessionReplaced => "8"

def jointsStr (j : Joints) : String :=
  s!"{j.thumb} {j.index} {j.middle} {j.ring} {j.little}"

def inputStr : Input → String
  | .tick => "0 0 0 0"
  | .command s g c => s!"1 {s} {g} {c}"
  | .rejected => "2 0 0 0"
  | .force v => s!"3 {v} 0 0"
  | .replaceSession => "4 0 0 0"

def stateStr (s : State) : String :=
  s!"{modeNum s.mode} {originNum s.origin} {s.ticksSinceValid} {s.validStreak} " ++
  s!"{optNum s.pendingTarget} {s.releaseStreak} {s.holdTicks} {optNum s.lastSeq} " ++
  s!"{s.target} {jointsStr s.joints} {s.lastForce} {if s.startup then 1 else 0}"

def outputStr (o : Output) : String :=
  s!"{jointsStr o.joints} {o.forceLimit} {replyNum o.reply} {eventNum o.event}"

/-- Parse the four input numbers of a trace line. -/
def parseInput (k a b c : Nat) : Option Input :=
  match k with
  | 0 => some .tick
  | 1 => some (.command a b c)
  | 2 => some .rejected
  | 3 => some (.force a)
  | 4 => some .replaceSession
  | _ => none

end Steadyhand.TraceFormat
