// Run control: every decision the supervisor makes around the proved state machine.
//
//   (lifecycle state, event, now) -> (next lifecycle state, effects)
//
// Decided here: who may send what, whether a force sample is acceptable, when a run
// starts, fails or restarts, and which step() input (if any) an event becomes.
//
// Run start (reset handshake): while waiting, the next run's id is pending and the
// wrapper announces it in every force reply. A run starts only on a valid force sample
// whose runEcho equals the pending id, which the force source sends only after it has
// reset its plant for that id. Valid samples with any other echo are answered "waiting":
// they are not step() inputs, earn no freshness and start nothing. There is no timeout;
// without an echo the supervisor stays waiting.
// Not done here: message I/O, timers, logging, and the state machine itself. This code
// never sees the state machine's state; it can only hand back an input for step().
//
// Plain C++ with no operating-system calls, so it builds and is tested on the host
// (tests/run_control_test.cpp). Identity arrives as plain numbers the wrapper took from
// the kernel's message information.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "../common/messages.h"
#include "step.h"

namespace steadyhand::rc {

// A session is the first connection the named process uses.
struct Session {
    std::int32_t pid = -1;    // set by the launcher
    std::int32_t scoid = -1;  // bound at the first message from that pid
};

struct Lifecycle {
    msg::Run run = msg::Run::WaitingForForce;
    msg::FailReason failReason = msg::FailReason::None;
    std::uint32_t runId = 0;         // the current or most recent run; 0 before the first
    std::uint32_t pendingRunId = 1;  // the run that starts on the echo; meaningful while waiting

    Session producer;
    Session forceSource;
    std::int32_t launcher = -1;

    bool haveForce = false;
    std::uint32_t lastSampleSeq = 0;
    std::uint64_t lastSampleNs = 0;
};

enum class EventKind : std::uint8_t {
    Tick,       // timer pulse; no sender
    Command,    // payload: command
    Force,      // payload: force
    Authorize,  // launcher only; payload: authorize
    Restart,    // launcher only
    Query,      // launcher only, changes nothing: status and quit
};

struct RunEvent {
    EventKind kind = EventKind::Tick;
    std::int32_t senderPid = -1;    // from the kernel, never from the message
    std::int32_t senderScoid = -1;  // from the kernel
    std::size_t msgLen = 0;         // bytes the sender sent
    msg::Command command{};
    msg::Force force{};
    msg::Authorize authorize{};
};

enum class ReplyKind : std::uint8_t {
    Ok,       // answer normally
    Refused,  // not the authorized sender
    NoRun,    // authorized command while no run is active
    Invalid,  // launcher request that names no known role
};

struct Effects {
    ReplyKind reply = ReplyKind::Ok;
    std::optional<Input> input;  // feed this to step()
    bool startRun = false;       // a new run starts: reset the state machine before the input

    // For the wrapper's log lines only.
    bool runFailed = false;                                    // this event latched Failed
    msg::FailReason ignoredSample = msg::FailReason::None;     // bad sample while waiting
    bool waitingForEcho = false;  // valid sample while waiting, without the pending id
};

// Advances `lc` in place and returns what the wrapper must do.
Effects handle(Lifecycle& lc, const RunEvent& ev, std::uint64_t nowNs);

}  // namespace steadyhand::rc
