import Steadyhand.Params

/-!
# Supervisor state machine

`step : State → Input → State × Output` is a pure function over natural numbers.
It has no clock and does no I/O. The QNX wrapper turns messages and timer pulses
into `Input` values in receive order, and applies the `Output`.

Outside this model, and not covered by any theorem about it: sender and session
authentication, source-receipt admission, force freshness and the run-level FAILED
latch, timer accuracy, and the simulator.

First draft. Choices the written plan left open were decided on 2026-11-21 and are
marked `DECIDED` where they apply.
-/

namespace Steadyhand

open Params

/-- Control modes. FAILED is a run-level latch in the wrapper, not a mode here. -/
inductive Mode where
  | active
  | holdSafe
  | relaxSafe
  | recovering
  deriving DecidableEq, Repr

/-- The two fallback modes. -/
def Mode.safe : Mode → Bool
  | .holdSafe => true
  | .relaxSafe => true
  | _ => false

/-- The safe mode that `recovering` came from and returns to. -/
inductive Origin where
  | hold
  | relax
  deriving DecidableEq, Repr

/-- Five joint targets in fixed-point angle units. -/
structure Joints where
  thumb : Nat
  index : Nat
  middle : Nat
  ring : Nat
  little : Nat
  deriving DecidableEq, Repr

inductive Input where
  /-- Timer pulse. -/
  | tick
  /-- Command from the authorized producer session that passed wrapper admission. -/
  | command (seq gesture confidence : Nat)
  /-- Command from the authorized producer session that the wrapper rejected
      (malformed, or failed source-receipt admission). Never refreshes anything. -/
  | rejected
  /-- Latest grip-force reading, already validated by the wrapper. -/
  | force (value : Nat)
  /-- The trusted launcher replaced the producer session. Only the wrapper builds this. -/
  | replaceSession
  deriving DecidableEq, Repr

inductive Reply where
  | none
  /-- Valid command, taken into account. -/
  | accepted
  /-- Valid command for a different target while holding; waiting for confirmation. -/
  | pending
  | rejected
  deriving DecidableEq, Repr

inductive Event where
  | enteredHold
  | enteredRelax
  | holdTimeout
  | recoveryStarted
  | recoveryFailed
  | recovered
  | targetChanged
  | commandRejected
  | sessionReplaced
  deriving DecidableEq, Repr

structure State where
  mode : Mode
  /-- Meaningful while `mode = recovering`; kept in step with the last safe mode. -/
  origin : Origin
  /-- Ticks since the last valid command. Saturating. -/
  ticksSinceValid : Nat
  /-- Consecutive valid commands in the current recovery attempt. -/
  validStreak : Nat
  /-- Candidate for a held-target change, and its consecutive valid commands. -/
  pendingTarget : Option Nat
  releaseStreak : Nat
  /-- Ticks in the current hold episode, across recovery attempts. Saturating. -/
  holdTicks : Nat
  /-- Last sequence number seen in this producer session. -/
  lastSeq : Option Nat
  /-- Current gesture target. -/
  target : Nat
  joints : Joints
  lastForce : Nat
  /-- True from power-on until the supervisor first reaches `active`. -/
  startup : Bool
  deriving DecidableEq, Repr

structure Output where
  joints : Joints
  forceLimit : Nat
  reply : Reply
  event : Option Event
  deriving DecidableEq, Repr

/-- Gesture 0. -/
def restGesture : Nat := 0

def restPose : Joints := ⟨0, 0, 0, 0, 0⟩

/-- Joint pose per gesture. PROVISIONAL values; the simulator owns the real table.
    0 rest, 1 open, 2 close, 3 pinch, 4 point, 5 lateral. Unknown gestures map to rest. -/
def pose : Nat → Joints
  | 1 => ⟨100, 100, 100, 100, 100⟩
  | 2 => ⟨900, 900, 900, 900, 900⟩
  | 3 => ⟨700, 700, 100, 100, 100⟩
  | 4 => ⟨800, 100, 900, 900, 900⟩
  | 5 => ⟨800, 600, 900, 900, 900⟩
  | _ => restPose

/-- Increment that stops at `counterMax` instead of wrapping. -/
def satSucc (n : Nat) : Nat := if n < counterMax then n + 1 else counterMax

/-- Move `cur` toward `goal` by at most `rate`. -/
def approach (cur goal rate : Nat) : Nat :=
  if cur < goal then min goal (cur + rate) else max goal (cur - rate)

def Joints.approach (cur goal : Joints) (rate : Nat) : Joints :=
  ⟨Steadyhand.approach cur.thumb goal.thumb rate,
   Steadyhand.approach cur.index goal.index rate,
   Steadyhand.approach cur.middle goal.middle rate,
   Steadyhand.approach cur.ring goal.ring rate,
   Steadyhand.approach cur.little goal.little rate⟩

/-- The hand counts as holding an object. -/
def State.holding (s : State) : Bool := holdThreshold < s.lastForce

/-- Commanded force limit for a mode. DECIDED: full cap in `active`, `holdForce` while
    holding or recovering from a hold, zero while relaxing. -/
def limitFor : Mode → Origin → Nat
  | .active, _ => forceCap
  | .holdSafe, _ => holdForce
  | .relaxSafe, _ => 0
  | .recovering, .hold => holdForce
  | .recovering, .relax => 0

def State.forceLimit (s : State) : Nat := limitFor s.mode s.origin

/-- Joint targets after one tick in the state's mode. -/
def State.advanceJoints (s : State) : Joints :=
  match s.mode, s.origin with
  | .active, _ => s.joints.approach (pose s.target) maxJointRate
  | .holdSafe, _ => s.joints
  | .recovering, .hold => s.joints
  | .relaxSafe, _ => s.joints.approach restPose relaxJointRate
  | .recovering, .relax => s.joints.approach restPose relaxJointRate

/-- Well-formed, in sequence and confident enough. -/
def State.validCommand (s : State) (seq gesture confidence : Nat) : Bool :=
  decide (gesture < nGestures) &&
  (match s.lastSeq with
   | none => true
   | some last => decide (last < seq)) &&
  decide (confFloor ≤ confidence)

/-- Initial state: relaxed and safe. DECIDED: the first producer session has to send
    `startupN` consecutive valid commands before it is followed. -/
def State.init : State where
  mode := .relaxSafe
  origin := .relax
  ticksSinceValid := 0
  validStreak := 0
  pendingTarget := none
  releaseStreak := 0
  holdTicks := 0
  lastSeq := none
  target := restGesture
  joints := restPose
  lastForce := 0
  startup := true

def State.clearPending (s : State) : State :=
  { s with pendingTarget := none, releaseStreak := 0 }

/-- Enter the hold fallback and start a new hold episode. -/
def State.toHold (s : State) : State :=
  { s.clearPending with mode := .holdSafe, origin := .hold, validStreak := 0, holdTicks := 0 }

/-- Enter the relax fallback. DECIDED: the gesture target becomes rest, so a later
    return to `active` does not replay the old grip. -/
def State.toRelax (s : State) : State :=
  { s.clearPending with
    mode := .relaxSafe, origin := .relax, validStreak := 0, holdTicks := 0,
    target := restGesture }

/-- Context-dependent fallback from `active`. -/
def State.toFallback (s : State) : State × Event :=
  if s.holding then (s.toHold, .enteredHold) else (s.toRelax, .enteredRelax)

/-- A failed recovery attempt returns to the safe mode it started from.
    The hold timer keeps running. -/
def State.backToOrigin (s : State) : State :=
  match s.origin with
  | .hold => { s with mode := .holdSafe, validStreak := 0 }
  | .relax => { s with mode := .relaxSafe, validStreak := 0 }

/-- Command age advanced by one tick. -/
def State.aged (s : State) : State :=
  { s with ticksSinceValid := satSucc s.ticksSinceValid }

/-- Hold episode advanced by one tick. -/
def State.heldTick (s : State) : State :=
  { s with holdTicks := satSucc s.holdTicks }

/-- Limit checks for a state whose command age has already been advanced.
    Strict limits. Hold timeout takes precedence over the command deadline. -/
def tickModes (s : State) : State × Option Event :=
  match s.mode with
  | .active =>
    if deadlineTicks < s.ticksSinceValid then (s.toFallback.1, some s.toFallback.2)
    else (s, none)
  | .holdSafe =>
    if holdTimeout < s.heldTick.holdTicks then (s.heldTick.toRelax, some .holdTimeout)
    else (s.heldTick, none)
  | .relaxSafe => (s, none)
  | .recovering =>
    match s.origin with
    | .hold =>
      if holdTimeout < s.heldTick.holdTicks then (s.heldTick.toRelax, some .holdTimeout)
      else if deadlineTicks < s.ticksSinceValid then
        (s.heldTick.backToOrigin, some .recoveryFailed)
      else (s.heldTick, none)
    | .relax =>
      if deadlineTicks < s.ticksSinceValid then (s.backToOrigin, some .recoveryFailed)
      else (s, none)

/-- Timer pulse without the joint update. Counters advance first; limits are checked
    in the same step. -/
def tickCore (s : State) : State × Option Event := tickModes s.aged

/-- Timer pulse: `tickCore`, then joints move one tick in the resulting mode. -/
def stepTick (s : State) : State × Option Event :=
  ({ (tickCore s).1 with joints := (tickCore s).1.advanceJoints }, (tickCore s).2)

/-- Consecutive valid commands for candidate `gesture`, counting this one. -/
def State.candidateCount (s : State) (gesture : Nat) : Nat :=
  if s.pendingTarget = some gesture then satSucc s.releaseStreak else 1

/-- Valid command while `active`. A different target while holding needs
    `releaseStreak` consecutive valid commands for that same candidate. -/
def stepActiveCommand (s : State) (gesture : Nat) : State × Reply × Option Event :=
  if gesture = s.target then
    (s.clearPending, .accepted, none)
  else if s.holding then
    if releaseStreak ≤ s.candidateCount gesture then
      ({ s.clearPending with target := gesture }, .accepted, some .targetChanged)
    else
      ({ s with pendingTarget := some gesture, releaseStreak := s.candidateCount gesture },
       .pending, none)
  else
    ({ s.clearPending with target := gesture }, .accepted, some .targetChanged)

/-- Consecutive valid commands needed to reach `active` from the current state. -/
def State.recoverThreshold (s : State) : Nat := if s.startup then startupN else recoverN

/-- Valid command in a safe mode or during recovery: count toward the threshold. -/
def stepRecoveryCommand (s : State) (origin : Origin) (streak : Nat) :
    State × Reply × Option Event :=
  if s.recoverThreshold ≤ streak then
    ({ s.clearPending with
       mode := .active, origin := origin, validStreak := 0, startup := false },
     .accepted, some .recovered)
  else
    ({ s with mode := .recovering, origin := origin, validStreak := streak },
     .accepted, if streak = 1 then some .recoveryStarted else none)

/-- Valid command: dispatch on the mode. -/
def stepValid (s : State) (gesture : Nat) : State × Reply × Option Event :=
  match s.mode with
  | .active => stepActiveCommand s gesture
  | .holdSafe => stepRecoveryCommand s .hold 1
  | .relaxSafe => stepRecoveryCommand s .relax 1
  | .recovering => stepRecoveryCommand s s.origin (satSucc s.validStreak)

/-- Authorized command that is not valid: rejected by the wrapper before it reached
    the model, or by `validCommand`. Never refreshes the command age. -/
def stepRejected (s : State) : State × Reply × Option Event :=
  match s.mode with
  | .active => (s.clearPending, .rejected, some .commandRejected)
  | .recovering => (s.backToOrigin, .rejected, some .recoveryFailed)
  | .holdSafe => (s, .rejected, some .commandRejected)
  | .relaxSafe => (s, .rejected, some .commandRejected)

/-- Record a strictly increasing sequence number. DECIDED: a well-sequenced command
    that fails only on confidence or gesture range still advances `lastSeq`, so its
    number cannot be reused. -/
def State.noteSeq (s : State) (seq : Nat) : State :=
  match s.lastSeq with
  | none => { s with lastSeq := some seq }
  | some last => if last < seq then { s with lastSeq := some seq } else s

/-- Command from the authorized producer session. -/
def stepCommand (s : State) (seq gesture confidence : Nat) : State × Reply × Option Event :=
  if s.validCommand seq gesture confidence then
    stepValid { s with lastSeq := some seq, ticksSinceValid := 0 } gesture
  else
    stepRejected (s.noteSeq seq)

/-- Force reading. Losing the holding condition clears a pending target change. -/
def stepForce (s : State) (value : Nat) : State :=
  match s.mode with
  | .active =>
    if holdThreshold < value then { s with lastForce := value }
    else { s.clearPending with lastForce := value }
  | .holdSafe => { s with lastForce := value }
  | .relaxSafe => { s with lastForce := value }
  | .recovering => { s with lastForce := value }

/-- Sequence numbers restart and streaks clear. -/
def State.resetSession (s : State) : State :=
  { s.clearPending with lastSeq := none, validStreak := 0 }

/-- Producer session replaced. Sequence numbers restart, streaks clear, and the
    supervisor enters or keeps a fallback. Never grants `active`. The hold timer
    is not reset. -/
def stepReplace (s : State) : State :=
  match s.mode with
  | .active => s.resetSession.toFallback.1
  | .recovering => s.resetSession.backToOrigin
  | .holdSafe => s.resetSession
  | .relaxSafe => s.resetSession

def mkOutput (s : State) (reply : Reply) (event : Option Event) : Output :=
  { joints := s.joints, forceLimit := s.forceLimit, reply := reply, event := event }

def step (s : State) : Input → State × Output
  | .tick =>
    ((stepTick s).1, mkOutput (stepTick s).1 .none (stepTick s).2)
  | .command seq gesture confidence =>
    ((stepCommand s seq gesture confidence).1,
     mkOutput (stepCommand s seq gesture confidence).1
       (stepCommand s seq gesture confidence).2.1 (stepCommand s seq gesture confidence).2.2)
  | .rejected =>
    ((stepRejected s).1, mkOutput (stepRejected s).1 (stepRejected s).2.1 (stepRejected s).2.2)
  | .force value =>
    (stepForce s value, mkOutput (stepForce s value) .none none)
  | .replaceSession =>
    (stepReplace s, mkOutput (stepReplace s) .none (some .sessionReplaced))

/-- Run a list of inputs from a state, collecting outputs. -/
def run (s : State) : List Input → State × List Output
  | [] => (s, [])
  | i :: rest =>
    let r := step s i
    let r' := run r.1 rest
    (r'.1, r.2 :: r'.2)

end Steadyhand
