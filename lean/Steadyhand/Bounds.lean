import Steadyhand.Proofs

/-!
# Representation bounds

The model in `Step.lean` computes with natural numbers, which have no upper limit. The C++
twin (`supervisor/step.h`, `step.cpp`) keeps every number in a `std::uint32_t`. This file
proves that the model never needs a number that such a field cannot hold. `u32` is `2 ^ 32`;
"fits" means "is below `u32`".

Where the words and a theorem statement differ, the statement is what holds.

## What is proved

Parameter relations, checked on the generated values of `Params.lean` by `decide`. The build
fails if `common/params.toml` is changed so that one of them stops holding.

- `limits_below_counterMax`: `deadlineTicks`, `holdTimeout`, `recoverN`, `startupN` and
  the parameter `releaseStreak` are each below `counterMax`. `deadlineTicks_lt_counterMax`
  is the first of these as its own theorem; property 2 in `Proofs.lean` relies on it.
- `params_fit`: `counterMax`, `forceSensorMax`, `forceCap` and `nGestures` are below `u32`,
  and so are `jointMax + maxJointRate` and `jointMax + relaxJointRate`. `jointMax` is 900;
  `pose_within` proves that no entry of any pose is above it.

Bounds on the state. `Bounded s` says, clause by clause:

- `ticksSinceValid`, `holdTicks`, `validStreak` and the stored `releaseStreak` are at most
  `counterMax`;
- `target` is below `nGestures`, and so is a pending candidate if there is one;
- each of the five joints is at most `jointMax`.

`step_bounded`: if `Bounded s`, then the state after one `step` is `Bounded`, for every
input whatsoever. No assumption is made about the input: its numbers may be of any size.
`init_bounded`: the initial state is `Bounded`. `reachable_bounded`: so is every state
reachable from it.

Two fields are not covered by `Bounded`, because the model copies them from inputs without
any limit of its own: `lastForce` (the last force reading) and `lastSeq` (the last sequence
number). For these the inputs have to fit. `Input.Fits i`: every number carried by `i` is
below `u32`. `State.Fits s`: `Bounded s`, `lastForce` is below `u32`, and so is `lastSeq`
if there is one.

`step_fits`: if the state fits and the input fits, the next state fits, every joint in the
output is below `u32`, and the force limit in the output is below `u32` (it is at most
`forceCap`, by `force_cap`). `init_fits`: the initial state fits. `reachable_fits`: so does
the state after any sequence of inputs that all fit.

## Why the two additions in `step.cpp` cannot overflow

This is an argument in words about the C++ text. It is not a theorem.

`step.cpp` has two additions and nothing else that can grow a number.

- `n + 1` in `satSucc` is evaluated only when `n < counterMax`, so its result is at most
  `counterMax`, which is below `u32` (`params_fit`).
- `cur + rate` in `approach` has no guard in the code. `cur` is a joint of the state, so
  under `Bounded` it is at most `jointMax`; `rate` is `maxJointRate` or `relaxJointRate`.
  The sum is below `u32` (`params_fit`). With the generated values it is at most 940.

`cur - rate` is guarded in the code and gives 0 where the model's natural-number
subtraction gives 0.

## Input ranges the wrapper must guarantee

1. Every number in an `Input` is below `2 ^ 32`. This holds by type: the fields of
   `msg::Command` (`seq`, `gesture`, `confidence`) and `msg::Force` (`value`) are
   `uint32_t`, and `supervisor/run_control.cpp` copies them into the `Input` unchanged.
2. A `force` input is at most `forceSensorMax`. The wrapper fails the run on a larger
   value, which then never reaches `step`. The theorems here do not need this rule; it is
   the wrapper's own.
3. `seq`, `gesture` and `confidence` have no narrower rule. A gesture that is out of range
   and a confidence below the floor are handled inside `step` (`validCommand`).

A limit that follows from rule 3, written down and not repaired: sequence numbers run out.
After a command with `seq = 2 ^ 32 - 1` has been seen, no later command of that producer
session can be valid, because no `uint32_t` is larger; the supervisor falls back at the
command deadline and stays in a safe mode until the launcher replaces the session
(`replaceSession`), which restarts the numbers. `seq_exhausted` states the model's side of
this: a command whose number is not above `lastSeq` is never valid. There is no wrapper
rule that prevents or repairs the exhaustion. A directed trace in `TraceGen.lean` runs it.

## What is not claimed

- These are statements about the Lean model. That `step.cpp` computes the same values is
  checked by replaying traces (`tests/trace_replay.cpp`), not proved. How much of
  `step.cpp` the traces reach is a separate question and is not answered here. It is
  answered in `docs/correspondence.md` (`make coverage`).
- Nothing is modelled or proved about `uint32_t` arithmetic itself, about the wrapper's own
  counters (run id, sample numbers, generation, statistics), timers or the event ring.
- `Bounded` gives upper bounds only. It does not say that a counter equals anything.
- Rule 2 is not used and not proved: `step_fits` holds for any force value below `u32`.

## Audit

`limits_below_counterMax`, `reachable_bounded` and `step_fits` are in `lean/Audit.lean`.
-/

namespace Steadyhand

open Params

/-- One more than the largest value of a C++ `std::uint32_t`. -/
def u32 : Nat := 2 ^ 32

/-- Largest joint value of any pose. -/
def jointMax : Nat := 900

/-! ## Parameter relations -/

/-- Property 2 reads a saturated command age as "above the deadline"; this is why it may. -/
theorem deadlineTicks_lt_counterMax : deadlineTicks < counterMax := by decide

theorem limits_below_counterMax :
    deadlineTicks < counterMax ∧ holdTimeout < counterMax ∧ recoverN < counterMax ∧
    startupN < counterMax ∧ Params.releaseStreak < counterMax := by decide

theorem params_fit :
    counterMax < u32 ∧ forceSensorMax < u32 ∧ forceCap < u32 ∧ nGestures < u32 ∧
    jointMax + maxJointRate < u32 ∧ jointMax + relaxJointRate < u32 := by decide

/-! ## Joints -/

/-- Every joint is at most `m`. -/
def Joints.Within (j : Joints) (m : Nat) : Prop :=
  j.thumb ≤ m ∧ j.index ≤ m ∧ j.middle ≤ m ∧ j.ring ≤ m ∧ j.little ≤ m

/-- Every joint is below `m`. -/
def Joints.Below (j : Joints) (m : Nat) : Prop :=
  j.thumb < m ∧ j.index < m ∧ j.middle < m ∧ j.ring < m ∧ j.little < m

theorem Joints.Within.below {j : Joints} {m n : Nat} (h : j.Within m) (hmn : m < n) :
    j.Below n :=
  ⟨Nat.lt_of_le_of_lt h.1 hmn, Nat.lt_of_le_of_lt h.2.1 hmn, Nat.lt_of_le_of_lt h.2.2.1 hmn,
   Nat.lt_of_le_of_lt h.2.2.2.1 hmn, Nat.lt_of_le_of_lt h.2.2.2.2 hmn⟩

theorem restPose_within : restPose.Within jointMax :=
  ⟨Nat.zero_le _, Nat.zero_le _, Nat.zero_le _, Nat.zero_le _, Nat.zero_le _⟩

/-- No entry of any pose is above `jointMax`, for every gesture number. -/
theorem pose_within (g : Nat) : (pose g).Within jointMax := by
  unfold pose
  split
  · exact ⟨by decide, by decide, by decide, by decide, by decide⟩
  · exact ⟨by decide, by decide, by decide, by decide, by decide⟩
  · exact ⟨by decide, by decide, by decide, by decide, by decide⟩
  · exact ⟨by decide, by decide, by decide, by decide, by decide⟩
  · exact restPose_within

theorem satSucc_le (n : Nat) : satSucc n ≤ counterMax := by
  unfold satSucc
  split <;> omega

theorem approach_le {cur goal m : Nat} (rate : Nat) (hc : cur ≤ m) (hg : goal ≤ m) :
    approach cur goal rate ≤ m := by
  unfold approach
  split
  · exact Nat.le_trans (Nat.min_le_left _ _) hg
  · exact Nat.max_le.mpr ⟨hg, Nat.le_trans (Nat.sub_le _ _) hc⟩

theorem Joints.approach_within {cur goal : Joints} {m : Nat} (rate : Nat)
    (hc : cur.Within m) (hg : goal.Within m) : (cur.approach goal rate).Within m :=
  ⟨approach_le rate hc.1 hg.1, approach_le rate hc.2.1 hg.2.1,
   approach_le rate hc.2.2.1 hg.2.2.1, approach_le rate hc.2.2.2.1 hg.2.2.2.1,
   approach_le rate hc.2.2.2.2 hg.2.2.2.2⟩

/-! ## Bounds on the state, for every input -/

/-- Every field of the state that the model itself computes stays inside a fixed bound. -/
structure Bounded (s : State) : Prop where
  ticksSinceValid : s.ticksSinceValid ≤ counterMax
  holdTicks : s.holdTicks ≤ counterMax
  validStreak : s.validStreak ≤ counterMax
  releaseStreak : s.releaseStreak ≤ counterMax
  target : s.target < nGestures
  pendingTarget : ∀ g, s.pendingTarget = some g → g < nGestures
  joints : s.joints.Within jointMax

/-- A state with the same bounded fields is bounded. -/
theorem Bounded.congr {s t : State} (h : Bounded s)
    (h1 : t.ticksSinceValid = s.ticksSinceValid) (h2 : t.holdTicks = s.holdTicks)
    (h3 : t.validStreak = s.validStreak) (h4 : t.releaseStreak = s.releaseStreak)
    (h5 : t.target = s.target) (h6 : t.pendingTarget = s.pendingTarget)
    (h7 : t.joints = s.joints) : Bounded t :=
  ⟨h1 ▸ h.ticksSinceValid, h2 ▸ h.holdTicks, h3 ▸ h.validStreak, h4 ▸ h.releaseStreak,
   h5 ▸ h.target, h6 ▸ h.pendingTarget, h7 ▸ h.joints⟩

theorem none_some {P : Prop} {a : Nat} (h : (none : Option Nat) = some a) : P := nomatch h

theorem restGesture_lt : restGesture < nGestures := by decide

theorem one_le_counterMax : 1 ≤ counterMax := by decide

theorem init_bounded : Bounded State.init :=
  ⟨Nat.zero_le _, Nat.zero_le _, Nat.zero_le _, Nat.zero_le _, restGesture_lt,
   fun _ hp => none_some hp, restPose_within⟩

theorem Bounded.clearPending {s : State} (h : Bounded s) : Bounded s.clearPending :=
  ⟨h.ticksSinceValid, h.holdTicks, h.validStreak, Nat.zero_le _, h.target,
   fun _ hp => none_some hp, h.joints⟩

theorem Bounded.toHold {s : State} (h : Bounded s) : Bounded s.toHold :=
  ⟨h.ticksSinceValid, Nat.zero_le _, Nat.zero_le _, Nat.zero_le _, h.target,
   fun _ hp => none_some hp, h.joints⟩

theorem Bounded.toRelax {s : State} (h : Bounded s) : Bounded s.toRelax :=
  ⟨h.ticksSinceValid, Nat.zero_le _, Nat.zero_le _, Nat.zero_le _, restGesture_lt,
   fun _ hp => none_some hp, h.joints⟩

theorem Bounded.toFallback {s : State} (h : Bounded s) : Bounded s.toFallback.1 := by
  unfold State.toFallback
  split
  · exact h.toHold
  · exact h.toRelax

theorem Bounded.backToOrigin {s : State} (h : Bounded s) : Bounded s.backToOrigin := by
  unfold State.backToOrigin
  split
  · exact ⟨h.ticksSinceValid, h.holdTicks, Nat.zero_le _, h.releaseStreak, h.target,
      h.pendingTarget, h.joints⟩
  · exact ⟨h.ticksSinceValid, h.holdTicks, Nat.zero_le _, h.releaseStreak, h.target,
      h.pendingTarget, h.joints⟩

theorem Bounded.aged {s : State} (h : Bounded s) : Bounded s.aged :=
  ⟨satSucc_le _, h.holdTicks, h.validStreak, h.releaseStreak, h.target, h.pendingTarget,
   h.joints⟩

theorem Bounded.heldTick {s : State} (h : Bounded s) : Bounded s.heldTick :=
  ⟨h.ticksSinceValid, satSucc_le _, h.validStreak, h.releaseStreak, h.target,
   h.pendingTarget, h.joints⟩

theorem tickModes_bounded (s : State) (h : Bounded s) : Bounded (tickModes s).1 := by
  unfold tickModes
  split
  · split
    · exact h.toFallback
    · exact h
  · split
    · exact h.heldTick.toRelax
    · exact h.heldTick
  · exact h
  · split
    · split
      · exact h.heldTick.toRelax
      · split
        · exact h.heldTick.backToOrigin
        · exact h.heldTick
    · split
      · exact h.backToOrigin
      · exact h

theorem advanceJoints_within (s : State) (h : Bounded s) :
    s.advanceJoints.Within jointMax := by
  unfold State.advanceJoints
  split
  · exact Joints.approach_within _ h.joints (pose_within _)
  · exact h.joints
  · exact h.joints
  · exact Joints.approach_within _ h.joints restPose_within
  · exact Joints.approach_within _ h.joints restPose_within

theorem stepTick_bounded (s : State) (h : Bounded s) : Bounded (stepTick s).1 :=
  have hb : Bounded (tickModes s.aged).1 := tickModes_bounded s.aged h.aged
  ⟨hb.ticksSinceValid, hb.holdTicks, hb.validStreak, hb.releaseStreak, hb.target,
   hb.pendingTarget, advanceJoints_within _ hb⟩

theorem candidateCount_le (s : State) (g : Nat) : s.candidateCount g ≤ counterMax := by
  unfold State.candidateCount
  split
  · exact satSucc_le _
  · exact one_le_counterMax

theorem Bounded.retarget {s : State} (h : Bounded s) {g : Nat} (hg : g < nGestures) :
    Bounded { s.clearPending with target := g } :=
  ⟨h.ticksSinceValid, h.holdTicks, h.validStreak, Nat.zero_le _, hg,
   fun _ hp => none_some hp, h.joints⟩

theorem stepActiveCommand_bounded (s : State) (g : Nat) (h : Bounded s)
    (hg : g < nGestures) : Bounded (stepActiveCommand s g).1 := by
  unfold stepActiveCommand
  split
  · exact h.clearPending
  · split
    · split
      · exact h.retarget hg
      · exact ⟨h.ticksSinceValid, h.holdTicks, h.validStreak, candidateCount_le s g, h.target,
          fun g' hp => by cases hp; exact hg, h.joints⟩
    · exact h.retarget hg

theorem stepRecoveryCommand_bounded (s : State) (o : Origin) (k : Nat) (h : Bounded s)
    (hk : k ≤ counterMax) : Bounded (stepRecoveryCommand s o k).1 := by
  unfold stepRecoveryCommand
  split
  · exact ⟨h.ticksSinceValid, h.holdTicks, Nat.zero_le _, Nat.zero_le _, h.target,
      fun _ hp => none_some hp, h.joints⟩
  · exact ⟨h.ticksSinceValid, h.holdTicks, hk, h.releaseStreak, h.target, h.pendingTarget,
      h.joints⟩

theorem stepValid_bounded (s : State) (g : Nat) (h : Bounded s) (hg : g < nGestures) :
    Bounded (stepValid s g).1 := by
  unfold stepValid
  split
  · exact stepActiveCommand_bounded s g h hg
  · exact stepRecoveryCommand_bounded s _ _ h one_le_counterMax
  · exact stepRecoveryCommand_bounded s _ _ h one_le_counterMax
  · exact stepRecoveryCommand_bounded s _ _ h (satSucc_le _)

theorem stepRejected_bounded (s : State) (h : Bounded s) : Bounded (stepRejected s).1 := by
  unfold stepRejected
  split
  · exact h.clearPending
  · exact h.backToOrigin
  · exact h
  · exact h

theorem noteSeq_bounded (s : State) (seq : Nat) (h : Bounded s) : Bounded (s.noteSeq seq) := by
  unfold State.noteSeq
  split
  · exact h.congr rfl rfl rfl rfl rfl rfl rfl
  · split
    · exact h.congr rfl rfl rfl rfl rfl rfl rfl
    · exact h

/-- A valid command names a gesture in range. -/
theorem validCommand_gesture {s : State} {seq g c : Nat}
    (h : s.validCommand seq g c = true) : g < nGestures := by
  unfold State.validCommand at h
  simp only [Bool.and_eq_true, decide_eq_true_eq] at h
  exact h.1.1

theorem stepCommand_bounded (s : State) (seq g c : Nat) (h : Bounded s) :
    Bounded (stepCommand s seq g c).1 := by
  unfold stepCommand
  split <;> rename_i hv
  · exact stepValid_bounded _ g
      ⟨Nat.zero_le _, h.holdTicks, h.validStreak, h.releaseStreak, h.target, h.pendingTarget,
       h.joints⟩ (validCommand_gesture hv)
  · exact stepRejected_bounded _ (noteSeq_bounded s seq h)

theorem stepForce_bounded (s : State) (v : Nat) (h : Bounded s) : Bounded (stepForce s v) := by
  unfold stepForce
  split
  · split
    · exact h.congr rfl rfl rfl rfl rfl rfl rfl
    · exact h.clearPending.congr rfl rfl rfl rfl rfl rfl rfl
  · exact h.congr rfl rfl rfl rfl rfl rfl rfl
  · exact h.congr rfl rfl rfl rfl rfl rfl rfl
  · exact h.congr rfl rfl rfl rfl rfl rfl rfl

theorem Bounded.resetSession {s : State} (h : Bounded s) : Bounded s.resetSession :=
  ⟨h.ticksSinceValid, h.holdTicks, Nat.zero_le _, Nat.zero_le _, h.target,
   fun _ hp => none_some hp, h.joints⟩

theorem stepReplace_bounded (s : State) (h : Bounded s) : Bounded (stepReplace s) := by
  unfold stepReplace
  split
  · exact h.resetSession.toFallback
  · exact h.resetSession.backToOrigin
  · exact h.resetSession
  · exact h.resetSession

/-- One step keeps the bounds, whatever the input carries. -/
theorem step_bounded (s : State) (i : Input) (h : Bounded s) : Bounded (step s i).1 := by
  cases i with
  | tick => exact stepTick_bounded s h
  | command seq g c => exact stepCommand_bounded s seq g c h
  | rejected => exact stepRejected_bounded s h
  | force v => exact stepForce_bounded s v h
  | replaceSession => exact stepReplace_bounded s h

/-- Every reachable state is inside the bounds. -/
theorem reachable_bounded (s : State) (h : Reachable s) : Bounded s := by
  induction h with
  | init => exact init_bounded
  | step s i _ ih => exact step_bounded s i ih

/-! ## Fields copied from inputs -/

/-- Every number carried by the input is below `u32`. -/
def Input.Fits : Input → Prop
  | .tick => True
  | .command seq gesture confidence => seq < u32 ∧ gesture < u32 ∧ confidence < u32
  | .rejected => True
  | .force value => value < u32
  | .replaceSession => True

/-- The two fields the model copies from inputs are below `u32`. -/
def Copied (s : State) : Prop :=
  s.lastForce < u32 ∧ ∀ n, s.lastSeq = some n → n < u32

/-- Every number in the state is below `u32`; the computed fields are inside `Bounded`. -/
structure State.Fits (s : State) : Prop where
  bounded : Bounded s
  lastForce : s.lastForce < u32
  lastSeq : ∀ n, s.lastSeq = some n → n < u32

/-- `t` has the force reading and the sequence number of `s`. -/
def Carry (s t : State) : Prop := t.lastForce = s.lastForce ∧ t.lastSeq = s.lastSeq

theorem Copied.carry {s t : State} (h : Copied s) (hc : Carry s t) : Copied t :=
  ⟨hc.1 ▸ h.1, hc.2 ▸ h.2⟩

theorem toFallback_carry (s : State) : Carry s s.toFallback.1 := by
  unfold State.toFallback
  split <;> exact ⟨rfl, rfl⟩

theorem backToOrigin_carry (s : State) : Carry s s.backToOrigin := by
  unfold State.backToOrigin
  split <;> exact ⟨rfl, rfl⟩

theorem tickModes_carry (s : State) : Carry s (tickModes s).1 := by
  unfold tickModes
  split
  · split
    · exact toFallback_carry s
    · exact ⟨rfl, rfl⟩
  · split <;> exact ⟨rfl, rfl⟩
  · exact ⟨rfl, rfl⟩
  · split
    · split
      · exact ⟨rfl, rfl⟩
      · split
        · exact ⟨(backToOrigin_carry s.heldTick).1, (backToOrigin_carry s.heldTick).2⟩
        · exact ⟨rfl, rfl⟩
    · split
      · exact backToOrigin_carry s
      · exact ⟨rfl, rfl⟩

theorem stepTick_carry (s : State) : Carry s (stepTick s).1 :=
  ⟨(tickModes_carry s.aged).1, (tickModes_carry s.aged).2⟩

theorem stepActiveCommand_carry (s : State) (g : Nat) : Carry s (stepActiveCommand s g).1 := by
  unfold stepActiveCommand
  split
  · exact ⟨rfl, rfl⟩
  · split
    · split <;> exact ⟨rfl, rfl⟩
    · exact ⟨rfl, rfl⟩

theorem stepRecoveryCommand_carry (s : State) (o : Origin) (k : Nat) :
    Carry s (stepRecoveryCommand s o k).1 := by
  unfold stepRecoveryCommand
  split <;> exact ⟨rfl, rfl⟩

theorem stepValid_carry (s : State) (g : Nat) : Carry s (stepValid s g).1 := by
  unfold stepValid
  split
  · exact stepActiveCommand_carry s g
  · exact stepRecoveryCommand_carry s _ _
  · exact stepRecoveryCommand_carry s _ _
  · exact stepRecoveryCommand_carry s _ _

theorem stepRejected_carry (s : State) : Carry s (stepRejected s).1 := by
  unfold stepRejected
  split
  · exact ⟨rfl, rfl⟩
  · exact backToOrigin_carry s
  · exact ⟨rfl, rfl⟩
  · exact ⟨rfl, rfl⟩

theorem noteSeq_copied (s : State) (seq : Nat) (h : Copied s) (hq : seq < u32) :
    Copied (s.noteSeq seq) := by
  unfold State.noteSeq
  split
  · exact ⟨h.1, fun n hn => by cases hn; exact hq⟩
  · split
    · exact ⟨h.1, fun n hn => by cases hn; exact hq⟩
    · exact h

theorem stepCommand_copied (s : State) (seq g c : Nat) (h : Copied s) (hq : seq < u32) :
    Copied (stepCommand s seq g c).1 := by
  unfold stepCommand
  split
  · have h0 : Copied { s with lastSeq := some seq, ticksSinceValid := 0 } :=
      ⟨h.1, fun n hn => by cases hn; exact hq⟩
    exact h0.carry (stepValid_carry _ g)
  · exact (noteSeq_copied s seq h hq).carry (stepRejected_carry _)

theorem stepForce_copied (s : State) (v : Nat) (h : Copied s) (hv : v < u32) :
    Copied (stepForce s v) := by
  unfold stepForce
  split
  · split <;> exact ⟨hv, h.2⟩
  · exact ⟨hv, h.2⟩
  · exact ⟨hv, h.2⟩
  · exact ⟨hv, h.2⟩

theorem resetSession_copied (s : State) (h : Copied s) : Copied s.resetSession :=
  ⟨h.1, fun _ hn => none_some hn⟩

theorem stepReplace_copied (s : State) (h : Copied s) : Copied (stepReplace s) := by
  unfold stepReplace
  split
  · exact (resetSession_copied s h).carry (toFallback_carry _)
  · exact (resetSession_copied s h).carry (backToOrigin_carry _)
  · exact resetSession_copied s h
  · exact resetSession_copied s h

theorem step_copied (s : State) (i : Input) (h : Copied s) (hi : i.Fits) :
    Copied (step s i).1 := by
  cases i with
  | tick => exact h.carry (stepTick_carry s)
  | command seq g c => exact stepCommand_copied s seq g c h hi.1
  | rejected => exact h.carry (stepRejected_carry s)
  | force v => exact stepForce_copied s v h hi
  | replaceSession => exact stepReplace_copied s h

/-- The output shows the joints of the new state. -/
theorem step_output_joints (s : State) (i : Input) : (step s i).2.joints = (step s i).1.joints := by
  cases i <;> rfl

theorem init_fits : State.init.Fits :=
  ⟨init_bounded, by decide, fun _ hn => none_some hn⟩

/-- A state that fits and an input that fits give a state and an output that fit. -/
theorem step_fits (s : State) (i : Input) (hs : s.Fits) (hi : i.Fits) :
    (step s i).1.Fits ∧ (step s i).2.joints.Below u32 ∧ (step s i).2.forceLimit < u32 := by
  have hb : Bounded (step s i).1 := step_bounded s i hs.bounded
  have hc : Copied (step s i).1 := step_copied s i ⟨hs.lastForce, hs.lastSeq⟩ hi
  refine ⟨⟨hb, hc.1, hc.2⟩, ?_, ?_⟩
  · rw [step_output_joints]
    exact hb.joints.below (by decide)
  · exact Nat.lt_of_le_of_lt (force_cap s i) params_fit.2.2.1

/-- The state after any sequence of inputs that all fit, from the initial state, fits. -/
theorem reachable_fits (is : List Input) (h : ∀ i ∈ is, i.Fits) : (stateAfter is).Fits := by
  induction is using trace_induction with
  | h0 => exact init_fits
  | h1 is i ih =>
    rw [stateAfter_snoc]
    exact (step_fits _ i (ih fun j hj => h j (List.mem_append_left _ hj))
      (h i (List.mem_append_right _ (List.mem_singleton.mpr rfl)))).1

/-! ## Sequence numbers run out -/

/-- A command whose number is not above the last one seen is not valid. With
    `last = 2 ^ 32 - 1` that is every number a `uint32_t` can hold. -/
theorem seq_exhausted (s : State) (last seq g c : Nat) (hl : s.lastSeq = some last)
    (hq : seq ≤ last) : s.validCommand seq g c = false := by
  unfold State.validCommand
  rw [hl]
  have : decide (last < seq) = false := decide_eq_false (Nat.not_lt.mpr hq)
  simp [this]

end Steadyhand
