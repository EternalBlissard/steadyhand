// Messages between the steadyhand processes. Plain structs, fixed-width fields, sent with
// MsgSend to the supervisor's channel. The first 16 bits are the message type; values
// start above _IO_MAX so they cannot be mistaken for QNX I/O messages.
//
// Direction of blocking sends: producer, force source and launcher send to the
// supervisor. The supervisor never sends to any of them; it only replies.
#pragma once

#include <cstdint>

namespace steadyhand::msg {

inline constexpr char kSupervisorName[] = "steadyhand-supervisor";

enum Type : std::uint16_t {
    kCommand = 0x5301,    // producer: one classified gesture
    kForce = 0x5302,      // force source: one grip-force sample
    kAuthorize = 0x5303,  // launcher: name the process allowed to act in a role
    kRestart = 0x5304,    // launcher: end the current run and announce the next one as pending
    kStatus = 0x5305,     // launcher: read-only snapshot for tests
    kQuit = 0x5306,       // launcher: write logs and exit
};

enum class Role : std::uint16_t { Producer = 1, ForceSource = 2 };

// Run lifecycle. Kept by the supervisor's wrapper, outside the proved state machine.
enum class Run : std::uint16_t {
    WaitingForForce = 0,  // no run: a run id is pending until the force source echoes it
    Running = 1,
    Failed = 2,           // latched until Restart
};

enum class FailReason : std::uint16_t {
    None = 0,
    ForceStale = 1,       // newest sample older than forceMaxAgeMs
    ForceOrder = 2,       // sample number did not increase
    ForceTimestamp = 3,   // sample timestamp in the future
    ForceRange = 4,       // value above forceSensorMax
    ForceMalformed = 5,   // wrong message size from the authorized force source
};

struct Command {
    std::uint16_t type;  // kCommand
    std::uint16_t reserved;
    std::uint32_t seq;         // strictly increasing within a producer session
    std::uint32_t gesture;
    std::uint32_t confidence;  // Q15
    std::uint64_t receiptId;   // reserved for source receipts; not checked yet
};

struct CommandReply {
    std::uint32_t runId;
    Run run;
    std::uint16_t reply;  // steadyhand::Reply; None when no run is active
    std::uint8_t mode;    // steadyhand::Mode after this command
    std::uint8_t pad[3];
};

struct Force {
    std::uint16_t type;  // kForce
    std::uint16_t reserved;
    std::uint32_t sampleSeq;      // strictly increasing
    std::uint64_t timestampNs;    // CLOCK_MONOTONIC when the sample was produced
    std::uint32_t value;
    std::uint32_t runEcho;        // newest pending run id the source has reset for; 0 before any
};

// The actuator snapshot. The force source takes one complete copy per reply and must
// check runId and run before using it. A reply does not prove the targets were applied.
//
// Reset handshake: while run == WaitingForForce the reply announces pendingRunId. The
// source resets its plant to the rest pose for that id and sends it back as Force.runEcho
// in every later sample. A run starts only on a valid sample carrying the pending id, so
// its first reading was taken after the reset.
struct ForceReply {
    std::uint32_t runId;
    std::uint32_t generation;  // inputs processed in this run; never decreases within a run
    Run run;
    std::uint16_t pad;
    std::uint32_t targets[5];  // thumb, index, middle, ring, little
    std::uint32_t forceLimit;  // 0 unless run == Running
    std::uint32_t pendingRunId;  // the run waiting for its echo; 0 unless run == WaitingForForce
};

struct Authorize {
    std::uint16_t type;  // kAuthorize
    Role role;
    std::int32_t pid;
};

struct Simple {
    std::uint16_t type;  // kRestart, kStatus, kQuit
    std::uint16_t reserved;
};

struct StatusReply {
    std::uint32_t runId;
    Run run;
    FailReason failReason;
    std::uint8_t mode;
    std::uint8_t origin;
    std::uint8_t startup;
    std::uint8_t pad;
    std::uint32_t target;
    std::uint32_t validStreak;
    std::uint32_t holdTicks;
    std::uint32_t ticksSinceValid;
    std::uint32_t lastForce;
    std::uint32_t thumb;
    std::uint32_t activations;       // Recovered events in this run
    std::uint32_t unauthorized;      // messages refused because of who sent them (all runs)
    std::uint32_t commandsNoRun;     // producer commands answered while no run was active
    std::uint32_t maxForceAgeUs;     // largest sample age seen at receipt in this run
    std::uint32_t receivePriority;   // priority the receive loop last ran at
    std::uint32_t pendingRunId;      // run waiting for its echo; 0 unless WaitingForForce
    std::uint32_t forceWaiting;      // valid samples answered "waiting" since start or the last restart
    std::uint32_t lastWaitingForce;  // value of the newest such sample
    std::uint32_t lastWaitingEcho;   // runEcho of the newest such sample
    std::uint32_t fingers[4];        // index, middle, ring, little (thumb is above)
};

}  // namespace steadyhand::msg
