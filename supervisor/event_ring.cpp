#include "event_ring.h"

#include <algorithm>

namespace steadyhand {

namespace {

bool before(msg::EventCursor x, msg::EventCursor y) {
    return x.runId != y.runId ? x.runId < y.runId : x.seq < y.seq;
}

}  // namespace

EventRing::EventRing(std::size_t capacity)
    : slots_(std::clamp(capacity, kMinCapacity, kMaxCapacity)) {}

void EventRing::push(msg::EventKind kind, std::uint16_t code, std::uint32_t a, std::uint32_t b,
                     std::uint32_t runId, std::uint32_t tick) {
    std::size_t slot;
    if (held_ == slots_.size()) {
        slot = first_;
        dropped_ = true;
        lastDropped_ = slots_[slot].at;
        first_ = (first_ + 1) % slots_.size();
    } else {
        slot = (first_ + held_) % slots_.size();
        ++held_;
    }
    slots_[slot] = msg::EventEntry{{runId, nextSeq_++}, tick, kind, code, a, b};
}

msg::EventCursor EventRing::oldest() const {
    return held_ == 0 ? msg::EventCursor{0, 0} : at(0).at;
}

msg::EventCursor EventRing::latest() const {
    return held_ == 0 ? msg::EventCursor{0, 0} : at(held_ - 1).at;
}

void EventRing::read(msg::EventCursor from, msg::EventsReply& reply) const {
    reply.flags = 0;
    reply.oldest = oldest();
    reply.latest = latest();
    reply.lostFirst = reply.lostLast = msg::EventCursor{0, 0};
    reply.count = 0;

    // {0, 0} asks for whatever is held and claims nothing about what came before.
    const bool fromOldest = from.runId == 0 && from.seq == 0;
    if (dropped_ && !fromOldest && !before(lastDropped_, from)) {
        reply.flags |= msg::kEventsLost;
        reply.lostFirst = from;
        reply.lostLast = lastDropped_;
    }

    // First held entry at or after `from`: entries are in cursor order.
    std::size_t lo = 0, hi = held_;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (before(at(mid).at, from)) lo = mid + 1;
        else hi = mid;
    }
    const std::size_t n = std::min<std::size_t>(held_ - lo, msg::kEventBatchMax);
    for (std::size_t i = 0; i < n; ++i) reply.events[i] = at(lo + i);
    reply.count = static_cast<std::uint32_t>(n);
    if (lo + n < held_) reply.flags |= msg::kEventsMore;

    if (n != 0) {
        const msg::EventCursor last = reply.events[n - 1].at;
        reply.next = {last.runId, last.seq + 1};
    } else {
        // Nothing at or after `from`: keep the reader's cursor, but never beyond one past
        // the newest entry, so a cursor from nowhere cannot skip what comes next.
        const msg::EventCursor end =
            held_ == 0 ? msg::EventCursor{0, 0} : msg::EventCursor{reply.latest.runId, reply.latest.seq + 1};
        reply.next = before(end, from) ? end : from;
    }
}

}  // namespace steadyhand
