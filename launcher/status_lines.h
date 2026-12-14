// Launcher status lines: the supervisor's status and event batches as text lines for a
// reader on the launcher's stdout (launcher -s). Output only; nothing here reads anything.
//
// The launcher's loop must never wait for whoever reads its stdout. So the loop only formats
// a line and puts it into a hand-over; one writer thread copies lines out under the lock and
// calls write() after unlocking. Every call the loop makes uses trylock: a taken lock means
// "not this loop", never a wait.
//
// Hand-over: two slots.
//   status  one line, the newest wins. A reader that stops reading misses old status lines.
//   events  one line. No event line is ever replaced or dropped: the loop asks the
//           supervisor for events only while eventsReady() says so, which it does not while
//           a line is still in the slot. A stalled reader therefore stops the launcher's
//           event reads; what the supervisor's ring overwrites meanwhile comes back later as
//           the supervisor's own lost range (kEventsLost).
//
// Lines, each one JSON object after its prefix, keys always in this order, '\n' at the end,
// at most kLineMax bytes:
//
//   @status {"v":1,"ms":N,"tickMs":N,"source":"RecordedEmg","runId":N,
//            "run":"WaitingForForce|Running|Failed",
//            "failReason":"None|ForceStale|ForceOrder|ForceTimestamp|ForceRange|ForceMalformed",
//            "mode":"ACTIVE|HOLD_SAFE|RELAX_SAFE|RECOVERING","target":N,"refused":N,"held":N,
//            "classifier":N}
//
//     ms       launcher time since its start when the reply came
//     tickMs   the supervisor's tick period (common/params.h)
//     refused  StatusReply.unauthorized
//     held     loops in which the launcher skipped its event read (Handover::held)
//     classifier  the number a kill or freeze request must name now: the newest classifier's
//              (launcher/lifecycle.h, Lifecycle::classifiers); 0 while there is none (before
//              the first, or between an end and the respawn). Unchanged during a freeze.
//     A run, fail reason or mode outside its enum is written as "?".
//
//   @events {"v":1,"ms":N,"runId":N,"run":"...","more":true|false,
//            "lost":null|[firstRunId,firstSeq,lastRunId,lastSeq],"next":[runId,seq],
//            "e":[[runId,seq,tick,kind,code,a,b],...]}
//
//     One EventsReply, numbers as in common/messages.h (kind and code numeric).
//
// No QNX headers: built for the host tests (tests/status_lines_test.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

#include <pthread.h>

#include "../common/messages.h"

namespace steadyhand::launch {

inline constexpr std::size_t kLineMax = 2048;  // the longest events line is 1291 bytes

// Both write the line with its '\n' and a closing 0 into buf and return the line's length
// without the 0, or 0 when it does not fit into `size` bytes or (events) count is above
// kEventBatchMax. Nothing usable is in buf then.
std::size_t formatStatus(const msg::StatusReply& r, std::uint64_t ms, std::uint64_t held, std::uint32_t classifier,
                         char* buf, std::size_t size);
std::size_t formatEvents(const msg::EventsReply& r, std::uint64_t ms, char* buf, std::size_t size);

// One side is the launcher's loop (putStatus, eventsReady, putEvents), the other the writer
// thread (take).
struct Handover {
    pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    char status[kLineMax];      // guarded by `lock`
    std::size_t statusLen = 0;  // guarded by `lock`; 0: empty
    char events[kLineMax];      // guarded by `lock`
    std::size_t eventsLen = 0;  // guarded by `lock`; 0: empty

    // The loop's own; no other thread touches these.
    char waiting[kLineMax];      // an events line that met a taken lock in putEvents()
    std::size_t waitingLen = 0;
    std::uint64_t held = 0;      // calls of eventsReady() that answered false

    // Never waits. False: the lock was taken and the slot is as it was; the caller offers
    // its next status line in a later loop. `n` is 1..kLineMax.
    bool putStatus(const char* line, std::size_t n);

    // Never waits. True: the events slot is empty and no line is waiting, so one event
    // request may be sent now. False counts in `held`.
    bool eventsReady();

    // Never waits and never loses the line. Only after eventsReady() answered true in the
    // same loop. `n` is 1..kLineMax.
    void putEvents(const char* line, std::size_t n);

    // The writer's side: copies both slots out and empties them. Each buffer has kLineMax
    // bytes; a length of 0 means that slot was empty.
    void take(char* eventsOut, std::size_t& eventsN, char* statusOut, std::size_t& statusN);
};

}  // namespace steadyhand::launch
