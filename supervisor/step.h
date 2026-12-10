// Supervisor state machine: the C++ twin of lean/Steadyhand/Step.lean.
//
// step() is a pure function over unsigned integers. No clock, no I/O, no allocation.
// It must agree with the Lean model on every input; tests/trace_replay.cpp checks
// that against traces generated from the model. Change both together.
//
// Not covered here or by the proofs: sender and session authentication, source
// receipts (run_control.cpp; a command that fails admission arrives here as the input
// Rejected), force freshness and the run-level FAILED latch, timer accuracy.
#pragma once

#include <cstdint>

namespace steadyhand {

enum class Mode : std::uint8_t { Active = 0, HoldSafe = 1, RelaxSafe = 2, Recovering = 3 };
enum class Origin : std::uint8_t { Hold = 0, Relax = 1 };
enum class Reply : std::uint8_t { None = 0, Accepted = 1, Pending = 2, Rejected = 3 };

// kNoEvent means no event was emitted by this step.
enum class Event : std::int8_t {
    None = -1,
    EnteredHold = 0,
    EnteredRelax = 1,
    HoldTimeout = 2,
    RecoveryStarted = 3,
    RecoveryFailed = 4,
    Recovered = 5,
    TargetChanged = 6,
    CommandRejected = 7,
    SessionReplaced = 8,
};

enum class InputKind : std::uint8_t {
    Tick = 0,            // timer pulse
    Command = 1,         // from the authorized producer session, admitted by the wrapper
    Rejected = 2,        // authorized command the wrapper rejected
    Force = 3,           // validated grip-force reading
    ReplaceSession = 4,  // trusted launcher replaced the producer session
};

struct Joints {
    std::uint32_t thumb, index, middle, ring, little;
    bool operator==(const Joints&) const = default;
};

struct Input {
    InputKind kind;
    std::uint32_t seq;         // Command
    std::uint32_t gesture;     // Command
    std::uint32_t confidence;  // Command, Q15
    std::uint32_t force;       // Force
};

struct State {
    Mode mode;
    Origin origin;                  // meaningful while mode == Recovering
    std::uint32_t ticksSinceValid;  // saturating
    std::uint32_t validStreak;
    bool hasPending;                // candidate for a held-target change
    std::uint32_t pendingTarget;
    std::uint32_t releaseStreak;
    std::uint32_t holdTicks;        // saturating, runs across recovery attempts
    bool hasLastSeq;
    std::uint32_t lastSeq;
    std::uint32_t target;
    Joints joints;
    std::uint32_t lastForce;
    bool startup;                   // true until the first activation
    bool operator==(const State&) const = default;
};

struct Output {
    Joints joints;
    std::uint32_t forceLimit;
    Reply reply;
    Event event;
    bool operator==(const Output&) const = default;
};

struct StepResult {
    State state;
    Output output;
};

State initialState();
StepResult step(const State& s, const Input& in);

}  // namespace steadyhand
