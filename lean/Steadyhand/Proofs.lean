import Steadyhand.Step

/-!
# Proofs about the supervisor model

Four properties were planned. This header says what is proved for each, in plain words.
Where the words and a theorem statement differ, the statement is what holds.

## 1. Force cap: proved

`force_cap`: for every state and every input, the force limit in the output of `step` is at
most `forceCap`.

- "Every state" means every value of `State`, reachable or not. No assumption.
- It is a statement about the limit the supervisor commands. It says nothing about the
  force the hand measures or applies.

## 2. Bounded logical reaction: proved, in ticks

Two theorems.

`crossing_tick`: for every state (reachable or not, in any mode), if the command age after
this tick's increment is above `deadlineTicks`, the state after that same tick is in a safe
mode (`holdSafe` or `relaxSafe`).

`reachable_fresh`: in every state reachable from `State.init` by any sequence of inputs, if
the mode is `active` or `recovering` then `ticksSinceValid ≤ deadlineTicks`. This one holds
for reachable states only; it is false for arbitrary states.

What these do not state:

- The bound is a number of ticks of the model, not milliseconds. That a tick arrives every
  period is the job of the wrapper and the timer and is not proved here.
- The command age is counted with `satSucc`, which stops at `counterMax` instead of
  wrapping. Reading the age as "ticks since the last valid command" relies on
  `deadlineTicks < counterMax`, so that an age stuck at `counterMax` is still above the
  deadline. In `Params.lean` the values are 8 and 65535. That relation is not a theorem in
  this file.
- Nothing is said about which commands count as valid beyond `validCommand` in `Step.lean`.

## 3. No premature recovery: step level only

`active_only_by_streak` is a statement about one step. The trace-level statement (the
streak counts consecutive valid commands since the last reset) is not done.

## 4. Held-target change gating: step level only

`held_target_change` is a statement about one step. The trace-level statement about the
candidate count is not done.

## Exclusions and audit

These are statements about `step` only. They say nothing about the QNX wrapper,
timers, the compiler, the simulator or the classifier.

`make proofs` (`tests/check_proofs.py`) fails if any Lean source uses `sorry`, or if one of
the five theorems named above depends on an axiom other than `propext`,
`Classical.choice` and `Quot.sound`. The audited list is `lean/Audit.lean`.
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

/-! ## Property 3: no premature recovery (step level) -/

theorem safe_ne_active {m : Mode} (hs : m.safe = true) (ha : m = .active) : False := by
  subst ha; cases hs

theorem tickModes_active (s : State) (h : (tickModes s).1.mode = .active) :
    s.mode = .active := by
  unfold tickModes at h
  split at h <;> rename_i hm
  · exact hm
  · split at h
    · cases h
    · exact h
  · exact h
  · split at h
    · split at h
      · cases h
      · split at h
        · exact (safe_ne_active (backToOrigin_safe _) h).elim
        · exact h
    · split at h
      · exact (safe_ne_active (backToOrigin_safe _) h).elim
      · exact h

theorem stepRejected_active (s : State) (h : (stepRejected s).1.mode = .active) :
    s.mode = .active := by
  unfold stepRejected at h
  split at h <;> rename_i hm
  · exact hm
  · exact (safe_ne_active (backToOrigin_safe _) h).elim
  · exact h
  · exact h

theorem stepRecoveryCommand_active (s : State) (o : Origin) (n : Nat)
    (h : (stepRecoveryCommand s o n).1.mode = .active) : s.recoverThreshold ≤ n := by
  unfold stepRecoveryCommand at h
  split at h
  · assumption
  · cases h

/-- Valid commands counted toward recovery once this command is included. -/
def State.streakAfter (s : State) : Nat :=
  match s.mode with
  | .recovering => satSucc s.validStreak
  | _ => 1

theorem stepValid_active (s : State) (g : Nat) (h0 : s.mode ≠ .active)
    (h : (stepValid s g).1.mode = .active) : s.recoverThreshold ≤ s.streakAfter := by
  unfold stepValid at h
  unfold State.streakAfter
  split at h <;> rename_i hm
  · exact absurd hm h0
  · simp only [hm]; exact stepRecoveryCommand_active _ _ _ h
  · simp only [hm]; exact stepRecoveryCommand_active _ _ _ h
  · simp only [hm]; exact stepRecoveryCommand_active _ _ _ h

/-- The only way into `active` from any other mode is a valid command from the
    authorized producer that completes the required streak: `startupN` before the
    first activation, `recoverN` afterwards. Ticks, force readings, rejected commands
    and session replacement never grant `active`. -/
theorem active_only_by_streak (s : State) (i : Input) (h0 : s.mode ≠ .active)
    (h1 : (step s i).1.mode = .active) :
    ∃ seq g c, i = .command seq g c ∧ s.validCommand seq g c = true ∧
      s.recoverThreshold ≤ s.streakAfter := by
  cases i with
  | tick => exact absurd (tickModes_active s.aged h1) h0
  | rejected => exact absurd (stepRejected_active s h1) h0
  | force v =>
    have h : (stepForce s v).mode = .active := h1
    rw [stepForce_mode] at h
    exact absurd h h0
  | replaceSession => exact (safe_ne_active (stepReplace_safe s) h1).elim
  | command seq g c =>
    have h : (stepCommand s seq g c).1.mode = .active := h1
    unfold stepCommand at h
    split at h <;> rename_i hv
    · have r := stepValid_active { s with lastSeq := some seq, ticksSinceValid := 0 } g h0 h
      exact ⟨seq, g, c, rfl, hv, r⟩
    · have h' := stepRejected_active _ h
      rw [noteSeq_mode] at h'
      exact absurd h' h0

/-! ## Property 4: held-target change gating (step level) -/

theorem toFallback_target_holding (s : State) (hh : s.holding = true) :
    s.toFallback.1.target = s.target := by
  unfold State.toFallback
  rw [if_pos hh]
  rfl

theorem tickModes_target (s : State) (ha : s.mode = .active) (hh : s.holding = true) :
    (tickModes s).1.target = s.target := by
  unfold tickModes
  split <;> rename_i hm
  · split
    · exact toFallback_target_holding s hh
    · rfl
  · exact absurd (ha.symm.trans hm) (by decide)
  · exact absurd (ha.symm.trans hm) (by decide)
  · exact absurd (ha.symm.trans hm) (by decide)

theorem stepRejected_target (s : State) (ha : s.mode = .active) :
    (stepRejected s).1.target = s.target := by
  unfold stepRejected
  split <;> rename_i hm
  · rfl
  · exact absurd (ha.symm.trans hm) (by decide)
  · rfl
  · rfl

theorem noteSeq_target (s : State) (seq : Nat) : (s.noteSeq seq).target = s.target := by
  unfold State.noteSeq
  split
  · rfl
  · split <;> rfl

theorem stepForce_target (s : State) (v : Nat) : (stepForce s v).target = s.target := by
  unfold stepForce
  split
  · split <;> rfl
  all_goals rfl

theorem stepReplace_target (s : State) (ha : s.mode = .active) (hh : s.holding = true) :
    (stepReplace s).target = s.target := by
  unfold stepReplace
  split <;> rename_i hm
  · exact toFallback_target_holding s.resetSession hh
  · exact absurd (ha.symm.trans hm) (by decide)
  · rfl
  · rfl

theorem stepActiveCommand_target (s : State) (g : Nat) (hh : s.holding = true)
    (ht : (stepActiveCommand s g).1.target ≠ s.target) :
    releaseStreak ≤ s.candidateCount g ∧ (stepActiveCommand s g).1.target = g := by
  by_cases hg : g = s.target
  · exfalso; apply ht
    unfold stepActiveCommand
    rw [if_pos hg]
    all_goals rfl
  · by_cases hc : releaseStreak ≤ s.candidateCount g
    · refine ⟨hc, ?_⟩
      unfold stepActiveCommand
      rw [if_neg hg, if_pos hh, if_pos hc]
      all_goals rfl
    · exfalso; apply ht
      unfold stepActiveCommand
      rw [if_neg hg, if_pos hh, if_neg hc]
      all_goals rfl

theorem stepValid_of_active (s : State) (g : Nat) (ha : s.mode = .active) :
    stepValid s g = stepActiveCommand s g := by
  unfold stepValid
  rw [ha]
  all_goals rfl

/-- While holding in `active`, the gesture target changes only on a valid command
    whose candidate has reached `releaseStreak` consecutive valid commands, and the
    new target is that candidate. Ticks, force readings, rejected commands and session
    replacement leave the held target alone. -/
theorem held_target_change (s : State) (i : Input) (ha : s.mode = .active)
    (hh : s.holding = true) (ht : (step s i).1.target ≠ s.target) :
    ∃ seq g c, i = .command seq g c ∧ s.validCommand seq g c = true ∧
      releaseStreak ≤ s.candidateCount g ∧ (step s i).1.target = g := by
  cases i with
  | tick => exact absurd (tickModes_target s.aged ha hh) ht
  | rejected => exact absurd (stepRejected_target s ha) ht
  | force v => exact absurd (stepForce_target s v) ht
  | replaceSession => exact absurd (stepReplace_target s ha hh) ht
  | command seq g c =>
    have ht0 : (stepCommand s seq g c).1.target ≠ s.target := ht
    by_cases hv : s.validCommand seq g c = true
    · have e : stepCommand s seq g c =
          stepActiveCommand { s with lastSeq := some seq, ticksSinceValid := 0 } g := by
        unfold stepCommand
        rw [if_pos hv]
        exact stepValid_of_active _ g ha
      rw [e] at ht0
      have r := stepActiveCommand_target
        { s with lastSeq := some seq, ticksSinceValid := 0 } g hh ht0
      refine ⟨seq, g, c, rfl, hv, r.1, ?_⟩
      show (stepCommand s seq g c).1.target = g
      rw [e]
      exact r.2
    · exfalso; apply ht0
      unfold stepCommand
      rw [if_neg hv, stepRejected_target _ (by rw [noteSeq_mode]; exact ha), noteSeq_target]

end Steadyhand
