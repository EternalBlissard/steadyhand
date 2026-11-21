import Steadyhand.Step

/-!
# Proofs about the supervisor model

Status of the four planned properties:

1. Force cap: `force_cap`.
2. Bounded logical reaction: `crossing_tick` and `reachable_fresh`.
3. No premature recovery: not started.
4. Held-target change gating: not started.

These are statements about `step` only. They say nothing about the QNX wrapper,
timers, the compiler, the simulator or the classifier.
-/

namespace Steadyhand

open Params

/-! ## Property 1: force cap -/

theorem limitFor_le (m : Mode) (o : Origin) : limitFor m o ≤ forceCap := by
  cases m <;> cases o <;> decide

/-- For every state and input, the commanded force limit is at most `forceCap`. -/
theorem force_cap (s : State) (i : Input) : (step s i).2.forceLimit ≤ forceCap := by
  cases i <;> exact limitFor_le _ _

/-! ## Property 2: bounded logical reaction -/

/-- Commands are being followed or counted toward recovery. -/
def Engaged (m : Mode) : Prop := m = .active ∨ m = .recovering

/-- In `active` or `recovering`, the command age is within the deadline. -/
def Fresh (s : State) : Prop := Engaged s.mode → s.ticksSinceValid ≤ deadlineTicks

/-- Either in a safe mode, or the command age is within the deadline. -/
def SafeOrFresh (s : State) : Prop :=
  s.mode.safe = true ∨ s.ticksSinceValid ≤ deadlineTicks

theorem safe_not_engaged {m : Mode} (h : m.safe = true) : ¬ Engaged m := by
  intro he
  cases m <;> simp [Mode.safe, Engaged] at h he

theorem fresh_of {s : State} (h : SafeOrFresh s) : Fresh s := by
  intro he
  rcases h with h | h
  · exact absurd he (safe_not_engaged h)
  · exact h

theorem toFallback_safe (s : State) : s.toFallback.1.mode.safe = true := by
  unfold State.toFallback
  split <;> rfl

theorem backToOrigin_safe (s : State) : s.backToOrigin.mode.safe = true := by
  unfold State.backToOrigin
  split <;> rfl

theorem tickModes_crossing (s : State) (hx : deadlineTicks < s.ticksSinceValid) :
    (tickModes s).1.mode.safe = true := by
  unfold tickModes
  split <;> rename_i hm <;> (repeat' split) <;>
    first
    | rfl
    | exact toFallback_safe _
    | exact backToOrigin_safe _
    | (show s.mode.safe = true; rw [hm]; rfl)
    | (rename_i hd; exact absurd hx hd)

/-- Crossing-Tick lemma: if the incremented command age exceeds the deadline, that
    same Tick ends in a safe mode. In particular this holds from `active` and
    `recovering`. -/
theorem crossing_tick (s : State) (hx : deadlineTicks < satSucc s.ticksSinceValid) :
    (step s .tick).1.mode.safe = true :=
  tickModes_crossing s.aged hx

theorem tickModes_safeOrFresh (s : State) : SafeOrFresh (tickModes s).1 := by
  unfold tickModes
  split <;> rename_i hm
  · split
    · exact Or.inl (toFallback_safe _)
    · rename_i hd; exact Or.inr (Nat.le_of_not_lt hd)
  · split
    · exact Or.inl rfl
    · exact Or.inl (by show s.mode.safe = true; rw [hm]; rfl)
  · exact Or.inl (by show s.mode.safe = true; rw [hm]; rfl)
  · split
    · split
      · exact Or.inl rfl
      · split
        · exact Or.inl (backToOrigin_safe _)
        · rename_i hd; exact Or.inr (Nat.le_of_not_lt hd)
    · split
      · exact Or.inl (backToOrigin_safe _)
      · rename_i hd; exact Or.inr (Nat.le_of_not_lt hd)

theorem tickCore_safeOrFresh (s : State) : SafeOrFresh (tickCore s).1 :=
  tickModes_safeOrFresh s.aged

theorem stepActiveCommand_tsv (s : State) (g : Nat) :
    (stepActiveCommand s g).1.ticksSinceValid = s.ticksSinceValid := by
  unfold stepActiveCommand
  split
  · rfl
  · split
    · split <;> rfl
    · rfl

theorem stepRecoveryCommand_tsv (s : State) (o : Origin) (n : Nat) :
    (stepRecoveryCommand s o n).1.ticksSinceValid = s.ticksSinceValid := by
  unfold stepRecoveryCommand
  split <;> rfl

theorem stepValid_safeOrFresh (s : State) (g : Nat) (h0 : s.ticksSinceValid = 0) :
    SafeOrFresh (stepValid s g).1 := by
  refine Or.inr ?_
  unfold stepValid
  split
  · rw [stepActiveCommand_tsv, h0]; exact Nat.zero_le _
  · rw [stepRecoveryCommand_tsv, h0]; exact Nat.zero_le _
  · rw [stepRecoveryCommand_tsv, h0]; exact Nat.zero_le _
  · rw [stepRecoveryCommand_tsv, h0]; exact Nat.zero_le _

theorem stepRejected_safeOrFresh (s : State) (hf : Fresh s) :
    SafeOrFresh (stepRejected s).1 := by
  unfold stepRejected
  split <;> rename_i hm
  · exact Or.inr (hf (Or.inl hm))
  · exact Or.inl (backToOrigin_safe _)
  · exact Or.inl (by show s.mode.safe = true; rw [hm]; rfl)
  · exact Or.inl (by show s.mode.safe = true; rw [hm]; rfl)

theorem noteSeq_mode (s : State) (seq : Nat) : (s.noteSeq seq).mode = s.mode := by
  unfold State.noteSeq
  split
  · rfl
  · split <;> rfl

theorem noteSeq_tsv (s : State) (seq : Nat) :
    (s.noteSeq seq).ticksSinceValid = s.ticksSinceValid := by
  unfold State.noteSeq
  split
  · rfl
  · split <;> rfl

theorem noteSeq_fresh (s : State) (seq : Nat) (hf : Fresh s) : Fresh (s.noteSeq seq) := by
  intro he
  rw [noteSeq_mode] at he
  rw [noteSeq_tsv]
  exact hf he

theorem stepCommand_safeOrFresh (s : State) (seq g c : Nat) (hf : Fresh s) :
    SafeOrFresh (stepCommand s seq g c).1 := by
  unfold stepCommand
  split
  · exact stepValid_safeOrFresh _ _ rfl
  · exact stepRejected_safeOrFresh _ (noteSeq_fresh s seq hf)

theorem stepForce_mode (s : State) (v : Nat) : (stepForce s v).mode = s.mode := by
  unfold stepForce
  split
  · split <;> rfl
  all_goals rfl

theorem stepForce_tsv (s : State) (v : Nat) :
    (stepForce s v).ticksSinceValid = s.ticksSinceValid := by
  unfold stepForce
  split
  · split <;> rfl
  all_goals rfl

theorem stepReplace_safe (s : State) : (stepReplace s).mode.safe = true := by
  unfold stepReplace
  split <;> rename_i hm
  · exact toFallback_safe _
  · exact backToOrigin_safe _
  · show s.mode.safe = true; rw [hm]; rfl
  · show s.mode.safe = true; rw [hm]; rfl

/-- Every input preserves freshness. -/
theorem step_fresh (s : State) (i : Input) (hf : Fresh s) : Fresh (step s i).1 := by
  cases i with
  | tick => exact fresh_of (tickCore_safeOrFresh s)
  | command seq g c => exact fresh_of (stepCommand_safeOrFresh s seq g c hf)
  | rejected => exact fresh_of (stepRejected_safeOrFresh s hf)
  | force v =>
    intro he
    show (stepForce s v).ticksSinceValid ≤ deadlineTicks
    rw [stepForce_tsv]
    apply hf
    have : (stepForce s v).mode = s.mode := stepForce_mode s v
    rw [← this]; exact he
  | replaceSession => exact fresh_of (Or.inl (stepReplace_safe s))

/-- States reachable from the initial state by any sequence of inputs. -/
inductive Reachable : State → Prop where
  | init : Reachable State.init
  | step (s : State) (i : Input) : Reachable s → Reachable (step s i).1

/-- Reachable-state invariant: no reachable `active` or `recovering` state has a
    command age above the deadline. -/
theorem reachable_fresh (s : State) (h : Reachable s) : Fresh s := by
  induction h with
  | init => exact fresh_of (Or.inl rfl)
  | step s i _ ih => exact step_fresh s i ih

end Steadyhand
