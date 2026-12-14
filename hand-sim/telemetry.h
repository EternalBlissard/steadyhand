// hand-sim telemetry: the plant's state as text lines over TCP, for a listener on the host.
//
// Output only. The sending side connects, closes the receiving half of the connection and
// from then on only sends. Nothing here takes input from the network, and nothing here
// talks to the launcher or the supervisor.
//
// Telemetry is part of hand-sim and shares its memory: the whole process, this code
// included, is trusted to keep the force observations honest. The second thread is a way to
// keep a slow listener from delaying the force loop, and nothing more than that.
//
// Hand-over: one slot with the newest snapshot. The force loop calls publish() once per
// period; publish() never waits. When the sender holds the lock at that moment the snapshot
// is dropped and counted. The sender copies the slot under the lock and sends after
// unlocking. Nothing queues; a line the listener never got shows as a gap in "seq".
//
// Line: one JSON object, keys always in this order, '\n' at the end, at most kLineMax bytes:
//
//   {"v":1,"seq":N,"tNs":N,"runId":N,"run":"Waiting|Running|Failed","gen":N,"echo":N,
//    "joints":[N,N,N,N,N],"targets":[N,N,N,N,N],"force":N,"limit":N,"driven":true|false,
//    "object":N|null,"skipped":N,"refused":N}
//
//   seq, tNs, echo   sample number, timestamp and runEcho of the force sample of this period
//   runId, run, gen  of the last accepted reply; 0, "Waiting", 0 before any
//   joints..driven   the plant after that reply was handled (after apply or reset)
//   force            the plant's reading; equals the sample's value except right after a reset
//   object           contact angle, or null for an empty hand
//   skipped          snapshots dropped by publish() so far
//   refused          replies refused by acceptReply() so far
//
// The pure part (Snapshot, Slot, formatLine, parseTarget) uses no QNX headers and is built
// for the host tests (tests/telemetry_test.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

#include <pthread.h>

#include "../common/messages.h"

namespace steadyhand::sim {

inline constexpr long kTelemetryPeriodMs = 20;  // the sender looks at the slot this often
inline constexpr long kSendTimeoutMs = 1000;    // a send that takes longer ends the connection
inline constexpr long kReconnectMs = 1000;      // at most one connect per this time
inline constexpr int kSendBufferBytes = 4096;   // asked of the socket: old lines must not pile up
inline constexpr std::size_t kLineMax = 400;    // every field at its largest value is 390 bytes

struct Snapshot {
    std::uint32_t sampleSeq = 0;
    std::uint64_t timestampNs = 0;
    std::uint32_t runId = 0;
    msg::Run run = msg::Run::WaitingForForce;
    std::uint32_t generation = 0;
    std::uint32_t runEcho = 0;
    std::uint32_t joints[5]{};
    std::uint32_t targets[5]{};
    std::uint32_t force = 0;
    std::uint32_t limit = 0;
    bool driven = false;
    bool hasObject = true;
    std::uint32_t contact = 0;
    std::uint64_t skipped = 0;  // filled in by Slot::publish()
    std::uint64_t refused = 0;
};

// The hand-over slot. One publisher (the force loop), one taker (the sender).
struct Slot {
    pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    Snapshot newest;            // guarded by `lock`
    bool filled = false;        // guarded by `lock`
    std::uint64_t skipped = 0;  // the publisher's own count; only publish() touches it

    // Never waits. False: the lock was taken, the slot is as it was and `skipped` went up.
    bool publish(const Snapshot& s);

    // Copies the newest snapshot out. False: nothing was published yet.
    bool take(Snapshot& out);
};

// Writes the line for `s` with its '\n' and a closing 0 into buf. Returns the line's length
// without the 0, or 0 when it does not fit into `size` bytes (nothing usable is in buf then).
std::size_t formatLine(const Snapshot& s, char* buf, std::size_t size);

struct Target {
    std::uint8_t ip[4]{};
    std::uint16_t port = 0;
};

// "<a>.<b>.<c>.<d>:<port>", decimal, each address part 0..255, port 1..65535, nothing else.
bool parseTarget(const char* text, Target& out);

// Starts the sender as a SCHED_FIFO thread at the telemetry priority of common/sched.h, whatever
// the caller runs at; the thread inherits the caller's run mask. `slot` must outlive the
// process's use of it (it is never stopped). False: no sender runs; the caller carries on.
bool startTelemetry(Slot& slot, const Target& target);

}  // namespace steadyhand::sim
