/-!
# Supervisor parameters

PROVISIONAL. These values are hand-written placeholders. The plan is to generate this
file and `common/params.h` from one source so the Lean model and the C++ twin cannot
drift. Only `tickMs`, `deadlineTicks` and `recoverN` have agreed starting values; the
rest are stand-ins until target measurements exist.

All quantities are natural numbers. Confidence is Q15 (0 .. 32767). Joint angles and
forces are fixed-point units defined by the simulator.
-/

namespace Steadyhand.Params

/-- Tick period in milliseconds. Documentation only: the model has no clock. -/
def tickMs : Nat := 10

/-- A command older than this many ticks is stale. Strict: fallback when age > limit. -/
def deadlineTicks : Nat := 8

/-- Consecutive valid commands needed to leave a safe mode. -/
def recoverN : Nat := 5

/-- Consecutive valid commands needed after power-on, before the supervisor has been
    `active` for the first time. Decided 2026-11-21. -/
def startupN : Nat := 3

/-- Consecutive valid commands for one candidate needed to change a held target. -/
def releaseStreak : Nat := 3

/-- Hold episode length after which the hand relaxes. Strict: relax when ticks > limit. -/
def holdTimeout : Nat := 500

/-- Minimum Q15 confidence for a valid command (about 0.6). -/
def confFloor : Nat := 19661

/-- Upper bound on any commanded force limit. -/
def forceCap : Nat := 800

/-- Commanded force limit while holding in a safe mode. Must not exceed `forceCap`. -/
def holdForce : Nat := 600

/-- The hand counts as holding an object when the last force reading exceeds this. -/
def holdThreshold : Nat := 100

/-- Number of gestures. Gesture 0 is rest. -/
def nGestures : Nat := 6

/-- Largest joint movement per tick while following commands. -/
def maxJointRate : Nat := 40

/-- Largest joint movement per tick while relaxing. -/
def relaxJointRate : Nat := 5

/-- Counters saturate here instead of wrapping. Must exceed every limit above. -/
def counterMax : Nat := 65535

end Steadyhand.Params
