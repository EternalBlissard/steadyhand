// Messages between the steadyhand processes. Plain structs, fixed-width fields, sent with
// MsgSend to the supervisor's channel. The first 16 bits are the message type; values
// start above _IO_MAX so they cannot be mistaken for QNX I/O messages.
//
// Direction of blocking sends: producer, force source and launcher send to the
// supervisor. The supervisor never sends to any of them; it only replies.
#pragma once

#include <cstddef>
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
    kEvents = 0x5307,     // launcher: read-only batch of supervisor events from a cursor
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

// ---- Supervisor events ---------------------------------------------------------------
//
// The supervisor keeps its events in a private ring of fixed size. A reader asks for a
// small batch starting at a cursor and is answered at once, also when nothing is new. The
// request changes nothing in the supervisor: it cannot enable commands or restart a run,
// and it is answered in every run status, also while Failed.
//
// Order: by run, then by sequence number. `seq` starts at 1 when a run starts and counts
// every entry until the next run starts. Entries made while no run is active (refusals
// while waiting, the restart request) carry the id of the most recent run, 0 before the
// first. The ring is not cleared at a restart, so a failed run stays readable until it is
// overwritten.

struct EventCursor {
    std::uint32_t runId;
    std::uint32_t seq;
};

enum class EventKind : std::uint16_t {
    Step = 1,              // code: steadyhand::Event, 0xFFFF for a mode change without an
                           // event; a: mode before; b: mode after
    RunStarted = 2,        // a: the force value the run started on
    RunFailed = 3,         // code: FailReason
    RestartRequested = 4,  // code: the run status that ended (Run); a: pending run id
    Refused = 5,           // code: the refused message type; a: sender pid; state unchanged
};

struct EventEntry {
    EventCursor at;
    std::uint32_t tick;  // timer pulses the supervisor had handled since it started
    EventKind kind;
    std::uint16_t code;
    std::uint32_t a;
    std::uint32_t b;
};

struct EventsRequest {
    std::uint16_t type;  // kEvents
    std::uint16_t reserved;
    EventCursor from;    // the first event wanted; {0, 0}: from the oldest held, and no
                         // loss is reported for anything overwritten before that
};

inline constexpr std::uint32_t kEventBatchMax = 16;

enum EventsFlags : std::uint16_t {
    kEventsLost = 1,       // events lostFirst..lostLast (both inclusive) were overwritten
                           // before this reader got them; lostFirst is the request cursor
    kEventsMore = 2,       // more events are held after this batch
    kEventsThrottled = 4,  // count is 0 because of the per-tick limit; ask again. `next`
                           // repeats the request cursor and no loss is reported yet
};

// The supervisor replies with the header and `count` entries, not always the whole struct.
struct EventsReply {
    std::uint32_t runId;  // current or most recent run
    Run run;
    std::uint16_t flags;    // EventsFlags
    EventCursor oldest;     // oldest and newest entry held; both {0, 0} while the ring is empty
    EventCursor latest;
    EventCursor next;       // cursor for the following request; after a read of the ring it
                            // is never beyond one past `latest`
    EventCursor lostFirst;  // meaningful only with kEventsLost
    EventCursor lostLast;
    std::uint32_t count;    // at most kEventBatchMax
    EventEntry events[kEventBatchMax];
};

static_assert(sizeof(EventCursor) == 8);
static_assert(sizeof(EventEntry) == 24);
static_assert(sizeof(EventsRequest) == 12);
static_assert(offsetof(EventsReply, events) == 52);
static_assert(sizeof(EventsReply) == 52 + kEventBatchMax * sizeof(EventEntry));

}  // namespace steadyhand::msg
