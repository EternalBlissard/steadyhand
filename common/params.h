// GENERATED from common/params.toml by common/gen_params.py. Do not edit.
#pragma once

#include <cstdint>

namespace steadyhand::params {

// Tick period in milliseconds. Documentation only: the model has no clock.
inline constexpr std::uint32_t tickMs = 10;

// A command older than this many ticks is stale. Strict: fallback when age > limit.
inline constexpr std::uint32_t deadlineTicks = 8;

// Consecutive valid commands needed to leave a safe mode.
inline constexpr std::uint32_t recoverN = 5;

// Consecutive valid commands needed after power-on, before the first activation.
inline constexpr std::uint32_t startupN = 3;

// Consecutive valid commands for one candidate needed to change a held target.
inline constexpr std::uint32_t releaseStreak = 3;

// Hold episode length after which the hand relaxes. Strict: relax when ticks > limit.
inline constexpr std::uint32_t holdTimeout = 500;

// Minimum Q15 confidence for a valid command (about 0.6).
inline constexpr std::uint32_t confFloor = 19661;

// Upper bound on any commanded force limit.
inline constexpr std::uint32_t forceCap = 800;

// Commanded force limit while holding in a safe mode. Must not exceed forceCap.
inline constexpr std::uint32_t holdForce = 600;

// The hand counts as holding an object when the last force reading exceeds this.
inline constexpr std::uint32_t holdThreshold = 100;

// Number of finger gestures: 0 rest, 1 open, 2 close, 3 pinch, 4 point.
inline constexpr std::uint32_t nGestures = 5;

// Largest joint movement per tick while following commands.
inline constexpr std::uint32_t maxJointRate = 40;

// Largest joint movement per tick while relaxing.
inline constexpr std::uint32_t relaxJointRate = 5;

// Counters saturate here instead of wrapping. Must exceed every limit above.
inline constexpr std::uint32_t counterMax = 65535;

// Wrapper only, not in the model. A force sample older than this fails the run. Chosen value; margin: docs/qemu-timing.md, Limits chosen.
inline constexpr std::uint32_t forceMaxAgeMs = 100;

// Wrapper only, not in the model. Largest force value the sensor can report.
inline constexpr std::uint32_t forceSensorMax = 1023;

// Wrapper only, not in the model. Margin: docs/qemu-timing.md, Limits chosen. A command citing a source receipt whose window ended longer ago than this is rejected. Strict: expired when age > limit.
inline constexpr std::uint32_t receiptMaxAgeMs = 100;

// Wrapper only, not in the model. Margin: docs/qemu-timing.md, Limits chosen. Source receipts the supervisor holds; the oldest is evicted when full.
inline constexpr std::uint32_t receiptCapacity = 16;

}  // namespace steadyhand::params
