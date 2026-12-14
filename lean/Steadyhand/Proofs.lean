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
  deadline. In `Params.lean` the values are 8 and 65535. That relation is the theorem
  `deadlineTicks_lt_counterMax` in `Bounds.lean`, checked on the generated values; the
  build fails if it stops holding.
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

## 4. Held-target change gating: proved, over traces, as commands in a row

`held_target_change` (one step, every state, reachable or not): while holding in `active`,
the target changes only on a command with `validCommand = true` whose candidate count
(`candidateCount`, the stored count plus this command) has reached `releaseStreak`; the new
target is that command's gesture. It is used below and stays as it was.

The trace. `stateAfter is` is the state after the inputs `is`, in order, from `State.init`
(`run` of `Step.lean`). `reachable_iff_stateAfter`: these are exactly the reachable states.

The row. `StreakSuffix is g n` says that the trace `is` ends with a stretch that holds
exactly `n` `command` inputs, each for gesture `g`, and otherwise only `tick` and `force`
inputs. Three meanings are fixed by that definition:

- Valid: each counted command has `validCommand = true` in the state it arrived in.
- In a row: between the counted commands there are only ticks and force readings. No other
  command (valid or not, for `g` or another gesture), no rejected command and no session
  replacement.
- It is a statement about the inputs from `State.init`. It is not a second counter that
  copies the model's reset rules.

`pending_count_sound`: after any trace `is`, if a candidate `g` is pending with stored count
`n` (the field `State.releaseStreak`), then `StreakSuffix is g n`. The stored count never
stands for more commands than really arrived in a row. On the same states: `n` is below the
parameter `releaseStreak`, the mode is `active`, the hand is holding and `g` is not the
target. `no_pending_zero`: without a candidate the stored count is 0.

`held_target_change_trace`: if the state after `is` is holding in `active` and the next
input changes the target, then that input is a command for the new target `g`, valid in that
state, and `StreakSuffix is g (releaseStreak - 1)`. With the changing command itself, the
last `releaseStreak` commands of the trace are valid commands for `g` in a row.

Two closed examples at the end of the file run one concrete trace: after two commands for
a new gesture the held target is unchanged, after the third it has changed.

What these do not state:

- Not an equality. The stored count can be lower than the row of valid commands for the
  candidate seen in the trace: a force reading at or below `holdThreshold`, or a tick that
  crosses the command deadline, clears the count without any command arriving. Proved is
  "never more than"; no theorem says the count is never less.
- Nothing for a hand that is not holding: there the target changes on one valid command.
- No liveness: no theorem says that `releaseStreak` valid commands in a row always change
  the target.
- Nothing about which gesture the classifier chooses, about wrapper admission, or about the
  time between commands. Any number of ticks and force readings may lie inside a row, as
  long as the deadline is not crossed and the force stays above `holdThreshold`.
- The count is built with `satSucc`. The proofs rely on `releaseStreak ≤ counterMax`
  (`releaseStreak_le_counterMax`, checked on the generated values 3 and 65535; the build
  fails if it stops holding). Nothing else depends on the value 3.

## A rejected command gives nothing: proved; receipt admission itself is not

The wrapper hands the model the input `rejected` for a command of the authorized producer
that it did not admit: a malformed one, and one whose source receipt is missing, unknown,
already used, expired, stamped in the future or for a window not later than the last one
cited. This theorem says what that input can and cannot do in the model.

`rejected_gives_nothing`: for every state `s` (reachable or not), with `t` the state after
`step s .rejected`:

- the command age, the last sequence number, the target and the joints of `t` are those of
  `s`: nothing is refreshed, no sequence number is used up, the hand is not moved;
- `t` is not `recovering`, and `t` is `active` only if `s` was: the input ends a recovery
  attempt and never starts or completes one;
- if `s` was `active`, `t` has no pending target change and a release count of 0;
- the reply is `rejected`.

What this does not state:

- Nothing about admission. That the wrapper produces `rejected` exactly for the commands
  named above is C++ code outside the model (`supervisor/run_control.cpp`), tested on the
  host (`tests/run_control_test.cpp`) and not proved. The registry of receipts, their age
  and the clock are not in the model at all.
- Nothing about what a receipt is worth. A receipt records that the source registered a
  window; no theorem and no test says the classifier computed its command from that window.
- The hold timer, the last force reading and the startup flag are not in the statement
  (they are unchanged as well, but that is not claimed here).
- It is one step. A later tick still ages the command and moves the joints as usual.

## Exclusions and audit

These are statements about `step` only. They say nothing about the QNX wrapper,
timers, the compiler, the simulator or the classifier. What is outside for each of these,
and how much of `step.cpp` the trace replay runs, is written down in `docs/correspondence.md`.

`make proofs` (`tests/check_proofs.py`) fails if any Lean source uses `sorry`, or if one of
the fourteen audited theorems depends on an axiom other than `propext`, `Classical.choice`
and `Quot.sound`. Eleven are in this file (`force_cap`, `crossing_tick`, `reachable_fresh`,
`active_only_by_streak`, `held_target_change`, `streak_counts_valid`, `attempt_broken`,
`active_after_streak`, `pending_count_sound`, `held_target_change_trace`,
`rejected_gives_nothing`) and three are in
`Bounds.lean` (`limits_below_counterMax`, `reachable_bounded`, `step_fits`). The audited
list is `lean/Audit.lean`.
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

/-! ## Property 4 over traces: the candidate count is backed by commands in a row -/

/-- The state after the input trace `is`, started from `State.init`. First input first. -/
def stateAfter (is : List Input) : State := (run State.init is).1

theorem run_snoc (s : State) (is : List Input) (i : Input) :
    (run s (is ++ [i])).1 = (step (run s is).1 i).1 := by
  induction is generalizing s with
  | nil => rfl
  | cons j rest ih => exact ih (step s j).1

/-- One more input at the end of the trace is one more `step`. -/
theorem stateAfter_snoc (is : List Input) (i : Input) :
    stateAfter (is ++ [i]) = (step (stateAfter is) i).1 :=
  run_snoc State.init is i

/-- Induction over traces that adds the newest input at the end. -/
theorem trace_induction {P : List Input → Prop} (h0 : P [])
    (h1 : ∀ is i, P is → P (is ++ [i])) : ∀ is, P is := by
  have h : ∀ l : List Input, P l.reverse := by
    intro l
    induction l with
    | nil => exact h0
    | cons a l ih => rw [List.reverse_cons]; exact h1 _ _ ih
  intro is
  have r := h is.reverse
  rw [List.reverse_reverse] at r
  exact r

/-- The states after a trace are exactly the reachable states, so the theorems below and
    `reachable_fresh` speak about the same states. -/
theorem reachable_iff_stateAfter (s : State) : Reachable s ↔ ∃ is, stateAfter is = s := by
  constructor
  · intro h
    induction h with
    | init => exact ⟨[], rfl⟩
    | step s i _ ih =>
      obtain ⟨is, his⟩ := ih
      exact ⟨is ++ [i], by rw [stateAfter_snoc, his]⟩
  · intro ⟨is, his⟩
    rw [← his]
    exact trace_induction (P := fun is => Reachable (stateAfter is)) Reachable.init
      (fun is i ih => by
        show Reachable (stateAfter (is ++ [i]))
        rw [stateAfter_snoc]
        exact Reachable.step _ i ih) is

/-- `StreakSuffix is g n`: the trace `is` ends with a stretch (a suffix) that holds exactly
    `n` `command` inputs, each for gesture `g` and each with `validCommand = true` in the
    state it arrived in (the state after the inputs before it), and otherwise only `tick`
    and `force` inputs. `nil` is the empty stretch; each other constructor lengthens the
    stretch by the newest input. No other `command`, no `rejected` and no `replaceSession`
    can be inside the stretch. -/
inductive StreakSuffix : List Input → Nat → Nat → Prop where
  | nil (is : List Input) (g : Nat) : StreakSuffix is g 0
  | tick {is : List Input} {g n : Nat} :
      StreakSuffix is g n → StreakSuffix (is ++ [.tick]) g n
  | force {is : List Input} {g n : Nat} (v : Nat) :
      StreakSuffix is g n → StreakSuffix (is ++ [.force v]) g n
  | command {is : List Input} {g n : Nat} (seq c : Nat) :
      StreakSuffix is g n → (stateAfter is).validCommand seq g c = true →
      StreakSuffix (is ++ [.command seq g c]) g (n + 1)

/-- The release threshold is within the counter's range, so a candidate count below the
    threshold is counted without saturating. Checked on the generated values: the build
    fails if `Params.lean` stops satisfying it. -/
theorem releaseStreak_le_counterMax : releaseStreak ≤ counterMax := by decide

/-- The invariant carried along a trace `is` ending in state `s`: without a candidate the
    stored count is 0; with candidate `g` the supervisor is holding in `active`, `g` is not
    the target, the stored count is below the threshold and is backed by that many valid
    commands for `g` in a row at the end of `is`. -/
def PendingInv (is : List Input) (s : State) : Prop :=
  (s.pendingTarget = none → s.releaseStreak = 0) ∧
  ∀ g, s.pendingTarget = some g →
    s.mode = .active ∧ s.holding = true ∧ g ≠ s.target ∧
    s.releaseStreak < releaseStreak ∧ StreakSuffix is g s.releaseStreak

/-- `t` has no candidate and a zero count. -/
def PCleared (t : State) : Prop := t.pendingTarget = none ∧ t.releaseStreak = 0

/-- `t` has the candidate and count of `s`; if `s` is `active`, `t` is too, with the same
    target, and still holding if `s` was. -/
def PKeeps (s t : State) : Prop :=
  t.pendingTarget = s.pendingTarget ∧ t.releaseStreak = s.releaseStreak ∧
  (s.mode = .active → t.mode = .active ∧ t.target = s.target ∧
    (s.holding = true → t.holding = true))

/-- A step that may lie inside a row (`tick`, `force`): it keeps the candidate, or clears it. -/
def Quiet (s t : State) : Prop := PKeeps s t ∨ PCleared t

/-- A step that ends a row: afterwards there is no candidate, or there was none to begin
    with because `s` is not `active`. -/
def Breaks (s t : State) : Prop :=
  PCleared t ∨
  (s.mode ≠ .active ∧ t.pendingTarget = s.pendingTarget ∧ t.releaseStreak = s.releaseStreak)

theorem PKeeps.same (s : State) : PKeeps s s := ⟨rfl, rfl, fun h => ⟨h, rfl, id⟩⟩

theorem PKeeps.of_inactive {s t : State} (hm : s.mode ≠ .active)
    (hp : t.pendingTarget = s.pendingTarget) (hc : t.releaseStreak = s.releaseStreak) :
    PKeeps s t := ⟨hp, hc, fun h => absurd h hm⟩

theorem inv_of_cleared (is : List Input) {t : State} (h : PCleared t) : PendingInv is t :=
  ⟨fun _ => h.2, fun g hg => by rw [h.1] at hg; cases hg⟩

theorem inv_of_breaks {is : List Input} {s t : State} (js : List Input)
    (hi : PendingInv is s) (hb : Breaks s t) : PendingInv js t := by
  rcases hb with h | ⟨hm, hp, hc⟩
  · exact inv_of_cleared js h
  · cases hs : s.pendingTarget with
    | none => exact inv_of_cleared js ⟨hp.trans hs, hc.trans (hi.1 hs)⟩
    | some g => exact absurd (hi.2 g hs).1 hm

theorem inv_of_quiet {is : List Input} {s t : State} (js : List Input)
    (hi : PendingInv is s) (hq : Quiet s t)
    (hx : ∀ g n, StreakSuffix is g n → StreakSuffix js g n) : PendingInv js t := by
  rcases hq with ⟨hp, hc, hk⟩ | h
  · refine ⟨fun hn => hc.trans (hi.1 (hp.symm.trans hn)), fun g hg => ?_⟩
    obtain ⟨ha, hh, ht, hlt, hs⟩ := hi.2 g (hp.symm.trans hg)
    obtain ⟨ta, tt, th⟩ := hk ha
    refine ⟨ta, th hh, ?_, ?_, ?_⟩
    · rw [tt]; exact ht
    · rw [hc]; exact hlt
    · rw [hc]; exact hx g _ hs
  · exact inv_of_cleared js h

theorem toFallback_pcleared (s : State) : PCleared s.toFallback.1 := by
  unfold State.toFallback
  split <;> exact ⟨rfl, rfl⟩

theorem backToOrigin_pending (s : State) :
    s.backToOrigin.pendingTarget = s.pendingTarget ∧
    s.backToOrigin.releaseStreak = s.releaseStreak := by
  unfold State.backToOrigin
  split <;> exact ⟨rfl, rfl⟩

theorem tickModes_quiet (s : State) : Quiet s (tickModes s).1 := by
  unfold tickModes
  split <;> rename_i hm
  · split
    · exact Or.inr (toFallback_pcleared s)
    · exact Or.inl (PKeeps.same s)
  · have hn : s.mode ≠ .active := by rw [hm]; intro h; cases h
    split
    · exact Or.inr ⟨rfl, rfl⟩
    · exact Or.inl (PKeeps.of_inactive hn rfl rfl)
  · exact Or.inl (PKeeps.same s)
  · have hn : s.mode ≠ .active := by rw [hm]; intro h; cases h
    split
    · split
      · exact Or.inr ⟨rfl, rfl⟩
      · split
        · exact Or.inl (PKeeps.of_inactive hn (backToOrigin_pending s.heldTick).1
            (backToOrigin_pending s.heldTick).2)
        · exact Or.inl (PKeeps.of_inactive hn rfl rfl)
    · split
      · exact Or.inl (PKeeps.of_inactive hn (backToOrigin_pending s).1
          (backToOrigin_pending s).2)
      · exact Or.inl (PKeeps.same s)

theorem stepTick_quiet (s : State) : Quiet s (step s .tick).1 :=
  tickModes_quiet s.aged

theorem stepForce_quiet (s : State) (v : Nat) : Quiet s (stepForce s v) := by
  unfold stepForce
  split <;> rename_i hm
  · split <;> rename_i hv
    · exact Or.inl ⟨rfl, rfl, fun h => ⟨h, rfl, fun _ => decide_eq_true hv⟩⟩
    · exact Or.inr ⟨rfl, rfl⟩
  all_goals exact Or.inl (PKeeps.of_inactive (by rw [hm]; intro h; cases h) rfl rfl)

theorem stepRejected_breaks (s : State) : Breaks s (stepRejected s).1 := by
  unfold stepRejected
  split <;> rename_i hm
  · exact Or.inl ⟨rfl, rfl⟩
  · exact Or.inr ⟨(by rw [hm]; intro h; cases h), (backToOrigin_pending s).1,
      (backToOrigin_pending s).2⟩
  · exact Or.inr ⟨(by rw [hm]; intro h; cases h), rfl, rfl⟩
  · exact Or.inr ⟨(by rw [hm]; intro h; cases h), rfl, rfl⟩

theorem noteSeq_pendingTarget (s : State) (seq : Nat) :
    (s.noteSeq seq).pendingTarget = s.pendingTarget := by
  unfold State.noteSeq
  split
  · rfl
  · split <;> rfl

theorem noteSeq_releaseStreak (s : State) (seq : Nat) :
    (s.noteSeq seq).releaseStreak = s.releaseStreak := by
  unfold State.noteSeq
  split
  · rfl
  · split <;> rfl

theorem stepRejected_noteSeq_breaks (s : State) (seq : Nat) :
    Breaks s (stepRejected (s.noteSeq seq)).1 := by
  rcases stepRejected_breaks (s.noteSeq seq) with h | ⟨hm, hp, hc⟩
  · exact Or.inl h
  · rw [noteSeq_mode] at hm
    exact Or.inr ⟨hm, hp.trans (noteSeq_pendingTarget s seq),
      hc.trans (noteSeq_releaseStreak s seq)⟩

theorem stepReplace_breaks (s : State) : Breaks s (stepReplace s) := by
  unfold stepReplace
  split
  · exact Or.inl (toFallback_pcleared _)
  · exact Or.inl ⟨(backToOrigin_pending s.resetSession).1,
      (backToOrigin_pending s.resetSession).2⟩
  · exact Or.inl ⟨rfl, rfl⟩
  · exact Or.inl ⟨rfl, rfl⟩

theorem stepRecoveryCommand_breaks (s : State) (o : Origin) (k : Nat)
    (hm : s.mode ≠ .active) : Breaks s (stepRecoveryCommand s o k).1 := by
  unfold stepRecoveryCommand
  split
  · exact Or.inl ⟨rfl, rfl⟩
  · exact Or.inr ⟨hm, rfl, rfl⟩

theorem stepValid_breaks (s : State) (g : Nat) (hm : s.mode ≠ .active) :
    Breaks s (stepValid s g).1 := by
  unfold stepValid
  split <;> rename_i hm'
  · exact absurd hm' hm
  · exact stepRecoveryCommand_breaks s _ _ hm
  · exact stepRecoveryCommand_breaks s _ _ hm
  · exact stepRecoveryCommand_breaks s _ _ hm

/-- A valid command in `active` either leaves no candidate (same target, completed change,
    or not holding), or leaves candidate `g` with the count `candidateCount g`, still below
    the threshold, and nothing else that matters changed. -/
theorem stepActiveCommand_cases (s : State) (g : Nat) :
    PCleared (stepActiveCommand s g).1 ∨
    (g ≠ s.target ∧ s.holding = true ∧ ¬ releaseStreak ≤ s.candidateCount g ∧
      (stepActiveCommand s g).1.pendingTarget = some g ∧
      (stepActiveCommand s g).1.releaseStreak = s.candidateCount g ∧
      (stepActiveCommand s g).1.mode = s.mode ∧
      (stepActiveCommand s g).1.target = s.target ∧
      (stepActiveCommand s g).1.lastForce = s.lastForce) := by
  by_cases hg : g = s.target
  · refine Or.inl ?_
    unfold stepActiveCommand
    rw [if_pos hg]
    exact ⟨rfl, rfl⟩
  · by_cases hh : s.holding = true
    · by_cases hc : releaseStreak ≤ s.candidateCount g
      · refine Or.inl ?_
        unfold stepActiveCommand
        rw [if_neg hg, if_pos hh, if_pos hc]
        exact ⟨rfl, rfl⟩
      · refine Or.inr ⟨hg, hh, hc, ?_, ?_, ?_, ?_, ?_⟩ <;>
          (unfold stepActiveCommand; rw [if_neg hg, if_pos hh, if_neg hc])
    · refine Or.inl ?_
      unfold stepActiveCommand
      rw [if_neg hg, if_neg hh]
      exact ⟨rfl, rfl⟩

/-- The count a command for `g` would reach is backed by the trace once that command is
    added: one more than a backed stored count, or a row of one. -/
theorem candidate_suffix (is : List Input) (s : State) (g : Nat) (js : List Input)
    (hi : PendingInv is s)
    (hx : ∀ n, StreakSuffix is g n → StreakSuffix js g (n + 1)) :
    StreakSuffix js g (s.candidateCount g) := by
  unfold State.candidateCount
  split <;> rename_i hp
  · obtain ⟨_, _, _, hlt, hs⟩ := hi.2 g hp
    have e : satSucc s.releaseStreak = s.releaseStreak + 1 := by
      unfold satSucc
      rw [if_pos (Nat.lt_of_lt_of_le hlt releaseStreak_le_counterMax)]
    rw [e]
    exact hx _ hs
  · exact hx 0 (.nil is g)

theorem stepCommand_pendingInv (is : List Input) (s : State) (seq g c : Nat)
    (js : List Input) (hi : PendingInv is s)
    (hx : s.validCommand seq g c = true →
      ∀ n, StreakSuffix is g n → StreakSuffix js g (n + 1)) :
    PendingInv js (stepCommand s seq g c).1 := by
  by_cases hv : s.validCommand seq g c = true
  · have e : stepCommand s seq g c =
        stepValid { s with lastSeq := some seq, ticksSinceValid := 0 } g := by
      unfold stepCommand
      rw [if_pos hv]
    rw [e]
    by_cases ha : s.mode = .active
    · rw [stepValid_of_active { s with lastSeq := some seq, ticksSinceValid := 0 } g ha]
      rcases stepActiveCommand_cases { s with lastSeq := some seq, ticksSinceValid := 0 } g
        with h | ⟨hg, hh, hnc, tp, tc, tm, tt, tf⟩
      · exact inv_of_cleared js h
      · refine ⟨fun hn => ?_, fun g' hg' => ?_⟩
        · rw [tp] at hn; cases hn
        · rw [tp] at hg'
          cases hg'
          refine ⟨tm.trans ha, ?_, ?_, ?_, ?_⟩
          · unfold State.holding
            rw [tf]
            exact hh
          · rw [tt]; exact hg
          · rw [tc]; exact Nat.lt_of_not_le hnc
          · rw [tc]; exact candidate_suffix is s g js hi (hx hv)
    · exact inv_of_breaks js hi (stepValid_breaks _ g ha)
  · have e : stepCommand s seq g c = stepRejected (s.noteSeq seq) := by
      unfold stepCommand
      rw [if_neg hv]
    rw [e]
    exact inv_of_breaks js hi (stepRejected_noteSeq_breaks s seq)

theorem stateAfter_pendingInv (is : List Input) : PendingInv is (stateAfter is) := by
  refine trace_induction (P := fun is => PendingInv is (stateAfter is)) ?_ ?_ is
  · exact inv_of_cleared [] ⟨rfl, rfl⟩
  · intro is i ih
    show PendingInv (is ++ [i]) (stateAfter (is ++ [i]))
    rw [stateAfter_snoc]
    cases i with
    | tick => exact inv_of_quiet _ ih (stepTick_quiet _) (fun _ _ h => .tick h)
    | force v => exact inv_of_quiet _ ih (stepForce_quiet _ v) (fun _ _ h => .force v h)
    | rejected => exact inv_of_breaks _ ih (stepRejected_breaks _)
    | replaceSession => exact inv_of_breaks _ ih (stepReplace_breaks _)
    | command seq g c =>
      exact stepCommand_pendingInv is _ seq g c _ ih (fun hv _ h => .command seq c h hv)

/-- The stored candidate count never over-counts. After any trace `is` from `State.init`
    with a candidate `g` pending, the trace ends with a stretch that holds exactly
    `releaseStreak` (the stored count) commands for `g`, each valid on arrival, and
    otherwise only ticks and force readings. Also: the stored count is below the threshold,
    the supervisor is holding in `active`, and `g` is not the current target. -/
theorem pending_count_sound (is : List Input) (g : Nat)
    (hp : (stateAfter is).pendingTarget = some g) :
    StreakSuffix is g (stateAfter is).releaseStreak ∧
    (stateAfter is).releaseStreak < releaseStreak ∧
    (stateAfter is).mode = .active ∧ (stateAfter is).holding = true ∧
    g ≠ (stateAfter is).target := by
  obtain ⟨ha, hh, ht, hlt, hs⟩ := (stateAfter_pendingInv is).2 g hp
  exact ⟨hs, hlt, ha, hh, ht⟩

/-- Without a candidate the stored count is 0. -/
theorem no_pending_zero (is : List Input) (hp : (stateAfter is).pendingTarget = none) :
    (stateAfter is).releaseStreak = 0 :=
  (stateAfter_pendingInv is).1 hp

/-- Property 4 over traces. Let `is` be any trace from `State.init` that ends holding in
    `active`. If the next input changes the target, that input is a valid command for the
    new target `g`, and `is` ends with a stretch that holds exactly `releaseStreak - 1`
    commands for `g`, each valid on arrival, and otherwise only ticks and force readings.
    With the changing command that is `releaseStreak` valid commands for `g` in a row. -/
theorem held_target_change_trace (is : List Input) (i : Input)
    (ha : (stateAfter is).mode = .active) (hh : (stateAfter is).holding = true)
    (ht : (step (stateAfter is) i).1.target ≠ (stateAfter is).target) :
    ∃ seq g c, i = .command seq g c ∧ (stateAfter is).validCommand seq g c = true ∧
      (step (stateAfter is) i).1.target = g ∧ StreakSuffix is g (releaseStreak - 1) := by
  obtain ⟨seq, g, c, hi, hv, hc, hg⟩ := held_target_change (stateAfter is) i ha hh ht
  refine ⟨seq, g, c, hi, hv, hg, ?_⟩
  unfold State.candidateCount at hc
  split at hc <;> rename_i hp
  · obtain ⟨hs, hlt, _⟩ := pending_count_sound is g hp
    have e : satSucc (stateAfter is).releaseStreak = (stateAfter is).releaseStreak + 1 := by
      unfold satSucc
      rw [if_pos (Nat.lt_of_lt_of_le hlt releaseStreak_le_counterMax)]
    rw [e] at hc
    have e2 : releaseStreak - 1 = (stateAfter is).releaseStreak := by omega
    rw [e2]
    exact hs
  · have e2 : releaseStreak - 1 = 0 := by omega
    rw [e2]
    exact .nil is g

/-- A closed trace: three valid commands leave startup, a force reading of 200 makes the
    hand hold, then commands for gesture 2 arrive. After `releaseStreak - 1` (two) of them
    the target is still rest and gesture 2 is the candidate with count 2. -/
example :
    (stateAfter [.command 1 1 30000, .command 2 1 30000, .command 3 1 30000, .force 200,
      .command 4 2 30000, .command 5 2 30000]).target = restGesture ∧
    (stateAfter [.command 1 1 30000, .command 2 1 30000, .command 3 1 30000, .force 200,
      .command 4 2 30000, .command 5 2 30000]).pendingTarget = some 2 ∧
    (stateAfter [.command 1 1 30000, .command 2 1 30000, .command 3 1 30000, .force 200,
      .command 4 2 30000, .command 5 2 30000]).releaseStreak = 2 := by decide

/-- The same trace with a third command for gesture 2: the target is now 2. -/
example :
    (stateAfter [.command 1 1 30000, .command 2 1 30000, .command 3 1 30000, .force 200,
      .command 4 2 30000, .command 5 2 30000, .command 6 2 30000]).target = 2 := by decide

/-! ## A rejected command gives nothing -/

/-- The input `rejected` (a command the wrapper did not admit: malformed, or failed
    source-receipt admission) refreshes nothing, uses up no sequence number, moves nothing,
    never leaves the state `recovering`, never makes it `active`, and in `active` clears a
    pending target change. For every state. Admission itself is outside the model. -/
theorem rejected_gives_nothing (s : State) :
    (step s .rejected).1.ticksSinceValid = s.ticksSinceValid ∧
    (step s .rejected).1.lastSeq = s.lastSeq ∧
    (step s .rejected).1.target = s.target ∧
    (step s .rejected).1.joints = s.joints ∧
    (step s .rejected).1.mode ≠ .recovering ∧
    ((step s .rejected).1.mode = .active → s.mode = .active) ∧
    (s.mode = .active →
      (step s .rejected).1.pendingTarget = none ∧ (step s .rejected).1.releaseStreak = 0) ∧
    (step s .rejected).2.reply = .rejected := by
  show (stepRejected s).1.ticksSinceValid = s.ticksSinceValid ∧
    (stepRejected s).1.lastSeq = s.lastSeq ∧
    (stepRejected s).1.target = s.target ∧
    (stepRejected s).1.joints = s.joints ∧
    (stepRejected s).1.mode ≠ .recovering ∧
    ((stepRejected s).1.mode = .active → s.mode = .active) ∧
    (s.mode = .active →
      (stepRejected s).1.pendingTarget = none ∧ (stepRejected s).1.releaseStreak = 0) ∧
    (mkOutput (stepRejected s).1 (stepRejected s).2.1 (stepRejected s).2.2).reply = .rejected
  unfold stepRejected mkOutput
  cases hm : s.mode
  all_goals cases ho : s.origin
  all_goals simp [State.clearPending, State.backToOrigin, hm, ho]

end Steadyhand
