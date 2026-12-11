/-!
# Supervisor parameters

GENERATED from common/params.toml by common/gen_params.py. Do not edit.

PROVISIONAL values, see the source file. All quantities are natural numbers.
-/

namespace Steadyhand.Params

/-- Tick period in milliseconds. Documentation only: the model has no clock. -/
def tickMs : Nat := 10

/-- A command older than this many ticks is stale. Strict: fallback when age > limit. -/
def deadlineTicks : Nat := 8

/-- Consecutive valid commands needed to leave a safe mode. -/
def recoverN : Nat := 5

/-- Consecutive valid commands needed after power-on, before the first activation. -/
def startupN : Nat := 3

/-- Consecutive valid commands for one candidate needed to change a held target. -/
def releaseStreak : Nat := 3

/-- Hold episode length after which the hand relaxes. Strict: relax when ticks > limit. -/
def holdTimeout : Nat := 500

/-- Minimum Q15 confidence for a valid command (about 0.6). -/
def confFloor : Nat := 19661

/-- Upper bound on any commanded force limit. -/
def forceCap : Nat := 800

/-- Commanded force limit while holding in a safe mode. Must not exceed forceCap. -/
def holdForce : Nat := 600

/-- The hand counts as holding an object when the last force reading exceeds this. -/
def holdThreshold : Nat := 100

/-- Number of finger gestures: 0 rest, 1 open, 2 close, 3 pinch, 4 point. -/
def nGestures : Nat := 5

/-- Largest joint movement per tick while following commands. -/
def maxJointRate : Nat := 40

/-- Largest joint movement per tick while relaxing. -/
def relaxJointRate : Nat := 5

/-- Counters saturate here instead of wrapping. Must exceed every limit above. -/
def counterMax : Nat := 65535

/-- Wrapper only, not in the model. A force sample older than this fails the run. Chosen value; margin: docs/qemu-timing.md, Limits chosen. -/
def forceMaxAgeMs : Nat := 100

/-- Wrapper only, not in the model. Largest force value the sensor can report. -/
def forceSensorMax : Nat := 1023

/-- Wrapper only, not in the model. Margin: docs/qemu-timing.md, Limits chosen. A command citing a source receipt whose window ended longer ago than this is rejected. Strict: expired when age > limit. -/
def receiptMaxAgeMs : Nat := 100

/-- Wrapper only, not in the model. Margin: docs/qemu-timing.md, Limits chosen. Source receipts the supervisor holds; the oldest is evicted when full. -/
def receiptCapacity : Nat := 16

end Steadyhand.Params
