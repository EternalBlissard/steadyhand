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

## 3. No premature recovery: proved, over traces, as a count of commands

The count. `Counted s n` says that `s` is reached from `State.init` by some sequence of
inputs, and that `n` is the count kept along that sequence by `countAfter`: it starts at 0;
after each input it is 0 if the state after the step is not in `recovering`; otherwise it
grows by one if the input was a command with `validCommand = true`, and stays as it was
for any other input. `reachable_counted`: every reachable state has such a count.

`streak_counts_valid`: if `Counted s n` and `s` is in `recovering`, then `validStreak = n`,
`1 ≤ n` and `n < recoverThreshold`; in every other mode `validStreak = 0` and `n = 0`.

`attempt_broken`: for every state in `recovering` (reachable or not), a rejected command, a
session replacement, or a command with `validCommand = false` leaves the supervisor in a
safe mode. The attempt is over and its count is 0, so none of these inputs can lie between
two counted commands of one attempt.

`active_after_streak`: if `Counted s n`, `s` is not in `active` and one step ends in
`active`, then the input was a command with `validCommand = true` and
`recoverThreshold ≤ n + 1`. `recoverThreshold` is `startupN` before the first activation
and `recoverN` afterwards. The step-level theorem `active_only_by_streak` is used for this
and stays as it was.

What these do not state:

- The reset is read from the model's mode: the count is 0 whenever the state after a step
  is not in `recovering`. It is not defined from the inputs alone. Which ticks end an
  attempt is therefore part of the model: a tick whose command age crosses the deadline
  does (`crossing_tick`); the tick that crosses the hold timeout also does in `tickModes`,
  but no theorem here is named for it.
- "In a row" means no rejected command, invalid command or session replacement in between.
  Ticks and force readings that leave the mode `recovering` may lie between the counted
  commands.
- The count is a number of commands, not a time.
- "Valid" means `validCommand` in `Step.lean` only. Wrapper admission is outside.
- `validStreak` is counted with `satSucc`. The equality relies on `startupN` and `recoverN`
  being below `counterMax` (`startupN_lt_counterMax`, `recoverN_lt_counterMax`, checked on
  the generated values 3, 5 and 65535; the build fails if they stop holding).

## 4. Held-target change gating: step level only

`held_target_change` is a statement about one step. The trace-level statement about the
candidate count is not done.

## Exclusions and audit

These are statements about `step` only. They say nothing about the QNX wrapper,
timers, the compiler, the simulator or the classifier.

`make proofs` (`tests/check_proofs.py`) fails if any Lean source uses `sorry`, or if one of
the eight audited theorems (`force_cap`, `crossing_tick`, `reachable_fresh`,
`active_only_by_streak`, `held_target_change`, `streak_counts_valid`, `attempt_broken`,
`active_after_streak`) depends on an axiom other than `propext`,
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

/-! ## Property 3 over traces: the streak counts the valid commands of the attempt -/

/-- The count of valid commands in the current recovery attempt after input `i`, met in
    state `s` with count `n`. If the state after the step is not `recovering`, no attempt
    is in progress and the count is 0 (the reset). Otherwise a command with
    `validCommand = true` adds one, and any other input leaves the count alone. Defined
    from the inputs and the mode only; it never reads `validStreak`. -/
def countAfter (s : State) (i : Input) (n : Nat) : Nat :=
  if (step s i).1.mode = .recovering then
    match i with
    | .command seq g c => if s.validCommand seq g c = true then n + 1 else n
    | _ => n
  else 0

/-- `Counted s n`: `s` is reachable from `State.init` by a sequence of inputs along which
    the count of `countAfter`, started at 0, ends at `n`. -/
inductive Counted : State → Nat → Prop where
  | init : Counted State.init 0
  | step (s : State) (n : Nat) (i : Input) :
      Counted s n → Counted (step s i).1 (countAfter s i n)

/-- Every reachable state carries a count. -/
theorem reachable_counted (s : State) (h : Reachable s) : ∃ n, Counted s n := by
  induction h with
  | init => exact ⟨0, .init⟩
  | step s i _ ih =>
    obtain ⟨n, hn⟩ := ih
    exact ⟨_, .step s n i hn⟩

/-- The recovery thresholds are below the counter's saturation point, so a streak below
    the threshold is counted without saturating. Checked on the generated values: the
    build fails if `Params.lean` stops satisfying it. -/
theorem startupN_lt_counterMax : startupN < counterMax := by decide

theorem recoverN_lt_counterMax : recoverN < counterMax := by decide

theorem recoverThreshold_lt_counterMax (s : State) : s.recoverThreshold < counterMax := by
  unfold State.recoverThreshold
  split
  · exact startupN_lt_counterMax
  · exact recoverN_lt_counterMax

/-- The invariant carried along a counted trace. -/
def StreakInv (s : State) (n : Nat) : Prop :=
  (s.mode = .recovering → s.validStreak = n ∧ 1 ≤ n ∧ n < s.recoverThreshold) ∧
  (s.mode ≠ .recovering → s.validStreak = 0 ∧ n = 0)

/-- `t` has the mode, streak and startup flag of `s`. -/
def Keeps (s t : State) : Prop :=
  t.mode = s.mode ∧ t.validStreak = s.validStreak ∧ t.startup = s.startup

/-- `t` is outside `recovering` with a cleared streak. -/
def Cleared (t : State) : Prop := t.mode ≠ .recovering ∧ t.validStreak = 0

/-- A step that counts nothing: it keeps mode, streak and startup flag, or it ends
    outside `recovering` with the streak cleared. -/
def Uncounted (s t : State) : Prop := Keeps s t ∨ Cleared t

theorem Uncounted.of_keeps {s t u : State} (h1 : Keeps s t) (h2 : Uncounted t u) :
    Uncounted s u := by
  rcases h2 with ⟨a, b, c⟩ | h
  · exact Or.inl ⟨a.trans h1.1, b.trans h1.2.1, c.trans h1.2.2⟩
  · exact Or.inr h

theorem inv_of_uncounted {s t : State} {n : Nat} (hi : StreakInv s n)
    (hu : Uncounted s t) : StreakInv t (if t.mode = .recovering then n else 0) := by
  rcases hu with ⟨hm, hv, hs⟩ | ⟨hm, hv⟩
  · by_cases hr : s.mode = .recovering
    · have hr' : t.mode = .recovering := hm.trans hr
      obtain ⟨h1, h2, h3⟩ := hi.1 hr
      rw [if_pos hr']
      refine ⟨fun _ => ⟨hv.trans h1, h2, ?_⟩, fun h => absurd hr' h⟩
      have e : t.recoverThreshold = s.recoverThreshold := by
        unfold State.recoverThreshold
        rw [hs]
      rw [e]
      exact h3
    · have hr' : t.mode ≠ .recovering := by rw [hm]; exact hr
      rw [if_neg hr']
      exact ⟨fun h => absurd h hr', fun _ => ⟨hv.trans (hi.2 hr).1, rfl⟩⟩
  · rw [if_neg hm]
    exact ⟨fun h => absurd h hm, fun _ => ⟨hv, rfl⟩⟩

theorem backToOrigin_cleared (s : State) : Cleared s.backToOrigin := by
  unfold State.backToOrigin
  split <;> exact ⟨(by intro h; cases h), rfl⟩

theorem toFallback_cleared (s : State) : Cleared s.toFallback.1 := by
  unfold State.toFallback
  split <;> exact ⟨(by intro h; cases h), rfl⟩

theorem tickModes_uncounted (s : State) : Uncounted s (tickModes s).1 := by
  unfold tickModes
  split <;> rename_i hm
  · split
    · exact Or.inr (toFallback_cleared s)
    · exact Or.inl ⟨rfl, rfl, rfl⟩
  · split
    · exact Or.inr ⟨(by intro h; cases h), rfl⟩
    · exact Or.inl ⟨rfl, rfl, rfl⟩
  · exact Or.inl ⟨rfl, rfl, rfl⟩
  · split
    · split
      · exact Or.inr ⟨(by intro h; cases h), rfl⟩
      · split
        · exact Or.inr (backToOrigin_cleared _)
        · exact Or.inl ⟨rfl, rfl, rfl⟩
    · split
      · exact Or.inr (backToOrigin_cleared _)
      · exact Or.inl ⟨rfl, rfl, rfl⟩

theorem stepTick_uncounted (s : State) : Uncounted s (step s .tick).1 :=
  tickModes_uncounted s.aged

theorem stepRejected_uncounted (s : State) : Uncounted s (stepRejected s).1 := by
  unfold stepRejected
  split
  · exact Or.inl ⟨rfl, rfl, rfl⟩
  · exact Or.inr (backToOrigin_cleared s)
  · exact Or.inl ⟨rfl, rfl, rfl⟩
  · exact Or.inl ⟨rfl, rfl, rfl⟩

theorem noteSeq_keeps (s : State) (seq : Nat) : Keeps s (s.noteSeq seq) := by
  unfold State.noteSeq
  split
  · exact ⟨rfl, rfl, rfl⟩
  · split <;> exact ⟨rfl, rfl, rfl⟩

theorem stepForce_uncounted (s : State) (v : Nat) : Uncounted s (stepForce s v) := by
  unfold stepForce
  split
  · split <;> exact Or.inl ⟨rfl, rfl, rfl⟩
  all_goals exact Or.inl ⟨rfl, rfl, rfl⟩

theorem stepReplace_uncounted (s : State) : Uncounted s (stepReplace s) := by
  unfold stepReplace
  split <;> rename_i hm
  · exact Or.inr (toFallback_cleared _)
  · exact Or.inr (backToOrigin_cleared _)
  · exact Or.inr ⟨(by show s.mode ≠ .recovering; rw [hm]; intro h; cases h), rfl⟩
  · exact Or.inr ⟨(by show s.mode ≠ .recovering; rw [hm]; intro h; cases h), rfl⟩

theorem stepActiveCommand_keeps (s : State) (g : Nat) : Keeps s (stepActiveCommand s g).1 := by
  unfold stepActiveCommand
  split
  · exact ⟨rfl, rfl, rfl⟩
  · split
    · split <;> exact ⟨rfl, rfl, rfl⟩
    · exact ⟨rfl, rfl, rfl⟩

/-- A counted command either completes the threshold and enters `active` with the streak
    cleared, or stays in `recovering` with the streak it was given. -/
theorem stepRecoveryCommand_cases (s : State) (o : Origin) (k : Nat) :
    (s.recoverThreshold ≤ k ∧ (stepRecoveryCommand s o k).1.mode = .active ∧
      (stepRecoveryCommand s o k).1.validStreak = 0) ∨
    (¬ s.recoverThreshold ≤ k ∧ (stepRecoveryCommand s o k).1.mode = .recovering ∧
      (stepRecoveryCommand s o k).1.validStreak = k ∧
      (stepRecoveryCommand s o k).1.startup = s.startup) := by
  by_cases h : s.recoverThreshold ≤ k
  · refine Or.inl ⟨h, ?_, ?_⟩ <;> (unfold stepRecoveryCommand; rw [if_pos h])
  · refine Or.inr ⟨h, ?_, ?_, ?_⟩ <;> (unfold stepRecoveryCommand; rw [if_neg h])

theorem stepRecoveryCommand_inv (s : State) (o : Origin) (n : Nat) :
    StreakInv (stepRecoveryCommand s o (n + 1)).1
      (if (stepRecoveryCommand s o (n + 1)).1.mode = .recovering then n + 1 else 0) := by
  rcases stepRecoveryCommand_cases s o (n + 1) with ⟨_, ha, hv⟩ | ⟨hk, hr, hv, hs⟩
  · have hne : (stepRecoveryCommand s o (n + 1)).1.mode ≠ .recovering := by
      rw [ha]; intro h; cases h
    rw [if_neg hne]
    exact ⟨fun h => absurd h hne, fun _ => ⟨hv, rfl⟩⟩
  · rw [if_pos hr]
    refine ⟨fun _ => ⟨hv, Nat.succ_le_succ (Nat.zero_le n), ?_⟩, fun h => absurd hr h⟩
    have e : (stepRecoveryCommand s o (n + 1)).1.recoverThreshold = s.recoverThreshold := by
      unfold State.recoverThreshold
      rw [hs]
    rw [e]
    exact Nat.lt_of_not_le hk

theorem stepValid_inv (s : State) (g n : Nat) (hi : StreakInv s n) :
    StreakInv (stepValid s g).1
      (if (stepValid s g).1.mode = .recovering then n + 1 else 0) := by
  unfold stepValid
  split <;> rename_i hm
  · have hk := stepActiveCommand_keeps s g
    have hne : (stepActiveCommand s g).1.mode ≠ .recovering := by
      rw [hk.1, hm]; intro h; cases h
    have hs : s.mode ≠ .recovering := by rw [hm]; intro h; cases h
    rw [if_neg hne]
    exact ⟨fun h => absurd h hne, fun _ => ⟨hk.2.1.trans (hi.2 hs).1, rfl⟩⟩
  · have hs : s.mode ≠ .recovering := by rw [hm]; intro h; cases h
    have h0 : n = 0 := (hi.2 hs).2
    subst h0
    exact stepRecoveryCommand_inv s .hold 0
  · have hs : s.mode ≠ .recovering := by rw [hm]; intro h; cases h
    have h0 : n = 0 := (hi.2 hs).2
    subst h0
    exact stepRecoveryCommand_inv s .relax 0
  · obtain ⟨h1, _, h3⟩ := hi.1 hm
    have e : satSucc s.validStreak = n + 1 := by
      rw [h1]
      unfold satSucc
      rw [if_pos (Nat.lt_trans h3 (recoverThreshold_lt_counterMax s))]
    rw [e]
    exact stepRecoveryCommand_inv s s.origin n

theorem stepCommand_inv (s : State) (seq g c n : Nat) (hi : StreakInv s n) :
    StreakInv (stepCommand s seq g c).1
      (if (stepCommand s seq g c).1.mode = .recovering then
        (if s.validCommand seq g c = true then n + 1 else n) else 0) := by
  by_cases hv : s.validCommand seq g c = true
  · have e : stepCommand s seq g c =
        stepValid { s with lastSeq := some seq, ticksSinceValid := 0 } g := by
      unfold stepCommand
      rw [if_pos hv]
    rw [e, if_pos hv]
    exact stepValid_inv _ g n hi
  · have e : stepCommand s seq g c = stepRejected (s.noteSeq seq) := by
      unfold stepCommand
      rw [if_neg hv]
    rw [e, if_neg hv]
    exact inv_of_uncounted hi
      (Uncounted.of_keeps (noteSeq_keeps s seq) (stepRejected_uncounted _))

theorem counted_inv (s : State) (n : Nat) (h : Counted s n) : StreakInv s n := by
  induction h with
  | init => exact ⟨fun h => (by cases h), fun _ => ⟨rfl, rfl⟩⟩
  | step s n i _ ih =>
    cases i with
    | tick => exact inv_of_uncounted ih (stepTick_uncounted s)
    | command seq g c => exact stepCommand_inv s seq g c n ih
    | rejected => exact inv_of_uncounted ih (stepRejected_uncounted s)
    | force v => exact inv_of_uncounted ih (stepForce_uncounted s v)
    | replaceSession => exact inv_of_uncounted ih (stepReplace_uncounted s)

/-- Along any trace from `State.init`: in `recovering`, `validStreak` equals the count of
    valid commands of the current attempt, which is at least 1 and below the threshold;
    in every other mode both `validStreak` and the count are 0. -/
theorem streak_counts_valid (s : State) (n : Nat) (h : Counted s n) :
    (s.mode = .recovering → s.validStreak = n ∧ 1 ≤ n ∧ n < s.recoverThreshold) ∧
    (s.mode ≠ .recovering → s.validStreak = 0 ∧ n = 0) :=
  counted_inv s n h

theorem stepRejected_recovering_safe (s : State) (hr : s.mode = .recovering) :
    (stepRejected s).1.mode.safe = true := by
  unfold stepRejected
  split <;> rename_i hm
  · exact absurd (hr.symm.trans hm) (by decide)
  · exact backToOrigin_safe _
  · exact absurd (hr.symm.trans hm) (by decide)
  · exact absurd (hr.symm.trans hm) (by decide)

/-- From `recovering`, a rejected command, a session replacement or a command that is not
    valid ends in a safe mode: the attempt is over, and by `countAfter` the count is 0.
    So no such input lies between two counted commands of one attempt. -/
theorem attempt_broken (s : State) (i : Input) (hr : s.mode = .recovering)
    (hi : i = .rejected ∨ i = .replaceSession ∨
      ∃ seq g c, i = .command seq g c ∧ s.validCommand seq g c = false) :
    (step s i).1.mode.safe = true := by
  rcases hi with rfl | rfl | ⟨seq, g, c, rfl, hv⟩
  · exact stepRejected_recovering_safe s hr
  · exact stepReplace_safe s
  · show (stepCommand s seq g c).1.mode.safe = true
    unfold stepCommand
    rw [if_neg (fun h => by rw [hv] at h; cases h)]
    exact stepRejected_recovering_safe _ (by rw [noteSeq_mode]; exact hr)

theorem streakAfter_le (s : State) (n : Nat) (hi : StreakInv s n) :
    s.streakAfter ≤ n + 1 := by
  unfold State.streakAfter
  split <;> rename_i hm
  · rw [(hi.1 hm).1]
    unfold satSucc
    split <;> omega
  · exact Nat.succ_le_succ (Nat.zero_le n)

/-- Property 3 over traces. On a state reached with count `n`, the only way into `active`
    from another mode is a valid command that brings the count of valid commands of the
    current attempt to at least `recoverThreshold`: `startupN` before the first
    activation, `recoverN` afterwards. -/
theorem active_after_streak (s : State) (n : Nat) (i : Input) (hc : Counted s n)
    (h0 : s.mode ≠ .active) (h1 : (step s i).1.mode = .active) :
    ∃ seq g c, i = .command seq g c ∧ s.validCommand seq g c = true ∧
      s.recoverThreshold ≤ n + 1 := by
  obtain ⟨seq, g, c, hi, hv, ht⟩ := active_only_by_streak s i h0 h1
  exact ⟨seq, g, c, hi, hv, Nat.le_trans ht (streakAfter_le s n (counted_inv s n hc))⟩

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
