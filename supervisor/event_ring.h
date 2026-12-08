// The supervisor's private ring of events, read in small batches from a run/sequence
// cursor (layouts and the cursor rule: common/messages.h).
//
// Fixed size, storage allocated once at construction. When it is full the oldest entry is
// overwritten, and a reader whose cursor was at or before an overwritten entry is told
// the exact range it lost. A read copies at most kEventBatchMax entries and finds its
// start by binary search, so the work per request does not grow with the backlog.
//
// Nothing here feeds back into the run control or the state machine. Plain C++ with no
// operating-system calls, so it builds and is tested on the host
// (tests/event_ring_test.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../common/messages.h"

namespace steadyhand {

class EventRing {
public:
    static constexpr std::size_t kMinCapacity = 8;
    static constexpr std::size_t kMaxCapacity = 1024;

    explicit EventRing(std::size_t capacity = kMaxCapacity);

    std::size_t capacity() const { return slots_.size(); }
    std::size_t held() const { return held_; }

    // A run starts: the next entry gets sequence number 1. Nothing is cleared.
    void startRun() { nextSeq_ = 1; }

    // Adds one entry stamped {runId, next sequence number}; overwrites the oldest if full.
    void push(msg::EventKind kind, std::uint16_t code, std::uint32_t a, std::uint32_t b,
              std::uint32_t runId, std::uint32_t tick);

    msg::EventCursor oldest() const;  // {0, 0} while empty
    msg::EventCursor latest() const;  // {0, 0} while empty

    // Fills flags (lost, more), oldest, latest, next, lostFirst, lostLast, count and the
    // first `count` entries held at or after `from`. Leaves runId and run alone.
    void read(msg::EventCursor from, msg::EventsReply& reply) const;

private:
    const msg::EventEntry& at(std::size_t i) const {  // i-th oldest held entry
        return slots_[(first_ + i) % slots_.size()];
    }

    std::vector<msg::EventEntry> slots_;
    std::size_t first_ = 0;  // slot of the oldest held entry
    std::size_t held_ = 0;
    std::uint32_t nextSeq_ = 1;
    bool dropped_ = false;
    msg::EventCursor lastDropped_{0, 0};  // newest overwritten entry
};

}  // namespace steadyhand
