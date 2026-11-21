import Steadyhand

/-!
# Trace generator

Runs the Lean model and prints one line per step, for `tests/trace_replay.cpp` to
replay through the C++ twin.

    R                      start a new trace from the initial state
    k a b c  <state>  <output>

Input:  k = 0 tick, 1 command (a = seq, b = gesture, c = confidence), 2 rejected,
        3 force (a = value), 4 replace session.
State:  mode origin ticksSinceValid validStreak pendingTarget releaseStreak holdTicks
        lastSeq target thumb index middle ring little lastForce startup
Output: thumb index middle ring little forceLimit reply event
`-1` stands for "none". State and output are the values after the step.

Usage: `lake exe tracegen > trace.txt`. Output is deterministic.
-/

open Steadyhand Steadyhand.Params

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

/-- Apply one input, print the line, return the new state. -/
def emit (out : IO.FS.Stream) (s : State) (i : Input) : IO State := do
  let r := step s i
  out.putStrLn s!"{inputStr i} {stateStr r.1} {outputStr r.2}"
  return r.1

def emitAll (out : IO.FS.Stream) (s : State) (inputs : List Input) : IO State := do
  let mut s := s
  for i in inputs do
    s ← emit out s i
  return s

/-- Print a trace from the initial state. -/
def trace (out : IO.FS.Stream) (inputs : List Input) : IO Unit := do
  out.putStrLn "R"
  let _ ← emitAll out State.init inputs

/-! ## Directed traces: every boundary named in the plan -/

def good : Nat := 32767

def cmds (start n gesture : Nat) (conf : Nat := good) : List Input :=
  (List.range n).map fun k => .command (start + k) gesture conf

def ticks (n : Nat) : List Input := List.replicate n .tick

/-- Close the hand: a command every 5 ticks, so the command deadline is never missed
    while the joints travel. -/
def closeHand : List Input :=
  (List.range 6).flatMap fun k => [Input.command (10 + k) 2 good] ++ ticks 5

/-- Power-on, then `active` with the hand closed around an object (target 2, holding).
    Ends 5 ticks after the last command. -/
def gripping : List Input :=
  cmds 1 startupN 2 ++ closeHand ++ [.force 400]

def directed : List (List Input) := [
  -- power-on streak: one short, then exact
  cmds 1 (startupN - 1) 2 ++ ticks 3,
  cmds 1 startupN 2 ++ cmds 10 1 2 ++ ticks 3,
  -- confidence exactly at the floor, and one below
  [.command 1 2 confFloor, .command 2 2 (confFloor - 1), .command 3 2 confFloor],
  -- gesture out of range; stale and repeated sequence numbers
  [.command 5 nGestures good, .command 5 2 good, .command 4 2 good, .command 6 2 good],
  -- deadline exactly at the limit (no fallback), then one tick more, empty hand
  cmds 1 startupN 1 ++ ticks deadlineTicks ++ ticks 1 ++ ticks 3,
  -- command before the boundary tick: age resets, no fallback
  cmds 1 startupN 1 ++ ticks deadlineTicks ++ cmds 10 1 1 ++ ticks 1,
  -- boundary tick before the command: fallback first, then recovery starts
  cmds 1 startupN 1 ++ ticks (deadlineTicks + 1) ++ cmds 10 1 1,
  -- fallback while gripping holds; recovery one short, then exact
  gripping ++ ticks (deadlineTicks + 1) ++ cmds 20 (recoverN - 1) 2 ++ ticks 2,
  gripping ++ ticks (deadlineTicks + 1) ++ cmds 20 recoverN 2 ++ ticks 2,
  -- recovery interrupted by an invalid command, a rejected one, and a missed deadline
  gripping ++ ticks (deadlineTicks + 1) ++ cmds 20 3 2 ++ [.command 30 2 0] ++ cmds 31 2 2,
  gripping ++ ticks (deadlineTicks + 1) ++ cmds 20 3 2 ++ [.rejected] ++ cmds 31 2 2,
  gripping ++ ticks (deadlineTicks + 1) ++ cmds 20 3 2 ++ ticks (deadlineTicks + 1),
  -- ticks and force readings inside a recovery streak do not break it
  gripping ++ ticks (deadlineTicks + 1) ++ cmds 20 2 2 ++ ticks 2 ++ [.force 410] ++ cmds 30 3 2,
  -- hold timeout exactly at the limit, then one more; and across recovery attempts
  gripping ++ ticks (deadlineTicks + 1) ++ ticks holdTimeout ++ ticks 1 ++ ticks 3,
  gripping ++ ticks (deadlineTicks + 1) ++ ticks (holdTimeout - 20) ++ cmds 20 2 2 ++ ticks 30,
  -- hold timeout and command deadline in the same tick: timeout wins
  gripping ++ ticks (deadlineTicks + 1) ++ ticks (holdTimeout - deadlineTicks - 1) ++
    cmds 20 1 2 ++ ticks (deadlineTicks + 1),
  -- held-target change: one short, exact, mixed candidates, current target clears
  gripping ++ cmds 20 (releaseStreak - 1) 1 ++ ticks 2,
  gripping ++ cmds 20 releaseStreak 1 ++ ticks 2,
  gripping ++ cmds 20 2 1 ++ cmds 30 1 3 ++ cmds 40 2 1 ++ ticks 2,
  gripping ++ cmds 20 2 1 ++ cmds 30 1 2 ++ cmds 40 2 1 ++ ticks 2,
  gripping ++ cmds 20 2 1 ++ [.rejected] ++ cmds 40 2 1,
  gripping ++ cmds 20 2 1 ++ [.command 30 1 0] ++ cmds 40 2 1,
  -- losing the grip clears the pending change; with an empty hand no confirmation
  gripping ++ cmds 20 2 1 ++ [.force holdThreshold] ++ cmds 40 1 1 ++ ticks 30,
  gripping ++ [.force (holdThreshold + 1)] ++ cmds 20 2 1 ++ [.force 0] ++ cmds 40 1 3,
  -- session replacement: active gripping, active empty, recovering, safe
  gripping ++ [.replaceSession] ++ cmds 0 recoverN 2,
  cmds 1 startupN 1 ++ [.replaceSession] ++ cmds 0 (recoverN - 1) 1 ++ ticks 2,
  gripping ++ ticks (deadlineTicks + 1) ++ cmds 20 3 2 ++ [.replaceSession] ++ cmds 0 recoverN 2,
  [.replaceSession] ++ cmds 5 startupN 1,
  -- replacement before the first activation keeps the power-on threshold
  cmds 1 2 1 ++ [.replaceSession] ++ cmds 0 startupN 1,
  -- counters saturate instead of wrapping
  ticks (counterMax + 10) ++ cmds 1 startupN 1,
  gripping ++ [.command 20 1 good] ++ ticks 3
]

/-! ## Random traces -/

/-- 64-bit linear congruential generator. Returns (new state, value in 0 .. 2^31-1). -/
def lcg (x : Nat) : Nat × Nat :=
  let x' := (x * 6364136223846793005 + 1442695040888963407) % 18446744073709551616
  (x', x' / 8589934592)

def pick (xs : Array Nat) (r : Nat) : Nat := xs[r % xs.size]!

/-- One random trace of `choices` draws. Bursts of ticks make deadline and hold-timeout
    transitions common. Sequence numbers mostly increase, sometimes repeat or restart. -/
def randomTrace (out : IO.FS.Stream) (seed choices : Nat) : IO Unit := do
  out.putStrLn "R"
  let mut s := State.init
  let mut rng := seed
  let mut seq := 0
  let confs := #[0, confFloor - 1, confFloor, confFloor + 1, good, good, good, good, good, good]
  let forces := #[0, holdThreshold, holdThreshold + 1, 400, 400, 800]
  for _ in [0:choices] do
    let (r1, a) := lcg rng
    let (r2, b) := lcg r1
    let (r3, c) := lcg r2
    rng := r3
    let k := a % 1000
    if k < 400 then
      s ← emit out s .tick
    else if k < 800 then
      let m := b % 100
      let q := if m < 90 then seq + 1 else if m < 95 then seq else 0
      if m < 90 then seq := seq + 1
      s ← emit out s (.command q (c % (nGestures + 2)) (pick confs (b / 100)))
    else if k < 900 then
      s ← emit out s (.force (pick forces b))
    else if k < 940 then
      s ← emit out s .rejected
    else if k < 960 then
      s ← emit out s .replaceSession
    else if k < 998 then
      s ← emitAll out s (ticks (deadlineTicks + 4))
    else
      s ← emitAll out s (ticks (holdTimeout + 10))

def main : IO Unit := do
  let out ← IO.getStdout
  for t in directed do
    trace out t
  for seed in [1:41] do
    randomTrace out (seed * 7919) 2500
