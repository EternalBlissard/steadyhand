import Steadyhand

/-!
Axiom audit, read by `tests/check_proofs.py` (`make proofs`). Not a lake target.

This file is the list of audited property theorems: one `#print axioms` line each.
The checker fails if a theorem named here is missing from the output or depends on
anything but `propext`, `Classical.choice` and `Quot.sound`.
-/

#print axioms Steadyhand.force_cap
#print axioms Steadyhand.crossing_tick
#print axioms Steadyhand.reachable_fresh
#print axioms Steadyhand.active_only_by_streak
#print axioms Steadyhand.held_target_change
#print axioms Steadyhand.streak_counts_valid
#print axioms Steadyhand.attempt_broken
#print axioms Steadyhand.active_after_streak
#print axioms Steadyhand.pending_count_sound
#print axioms Steadyhand.held_target_change_trace
#print axioms Steadyhand.rejected_gives_nothing
#print axioms Steadyhand.limits_below_counterMax
#print axioms Steadyhand.reachable_bounded
#print axioms Steadyhand.step_fits
