// Host tests for the supervisor's event ring (supervisor/event_ring.cpp): batches from a
// cursor, the exact lost range after a wrap, cursors from an older run and from nowhere.
//
//   event_ring_test
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdio>
#include <string>

#include "../common/messages.h"
#include "../supervisor/event_ring.h"

using namespace steadyhand;
using msg::EventCursor;
using msg::EventKind;
using msg::EventsReply;

namespace {

int checks = 0;
int failures = 0;

void expect(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAIL %s\n", what.c_str());
    }
}

bool same(EventCursor x, EventCursor y) { return x.runId == y.runId && x.seq == y.seq; }

// n entries in run `run`; a = the entry's own sequence number, so a copy can be checked.
void fill(EventRing& ring, std::uint32_t run, std::uint32_t firstSeq, std::uint32_t n) {
    for (std::uint32_t i = 0; i < n; ++i)
        ring.push(EventKind::Refused, 7, firstSeq + i, run, run, 100 + firstSeq + i);
}

EventsReply read(const EventRing& ring, EventCursor from) {
    EventsReply r{};
    r.runId = 0xAAAA;  // read() must leave these two alone
    r.run = msg::Run::Failed;
    ring.read(from, r);
    return r;
}

// The batch is `count` consecutive entries starting at `first`.
bool consecutive(const EventsReply& r, EventCursor first) {
    for (std::uint32_t i = 0; i < r.count; ++i) {
        const msg::EventEntry& e = r.events[i];
        if (e.at.runId != first.runId || e.at.seq != first.seq + i) return false;
        if (e.a != e.at.seq || e.b != e.at.runId || e.tick != 100 + e.at.seq) return false;
        if (e.kind != EventKind::Refused || e.code != 7) return false;
    }
    return true;
}

void emptyRing() {
    EventRing ring(32);
    EventsReply r = read(ring, {0, 0});
    expect(r.count == 0 && r.flags == 0, "empty: no entries, no flags");
    expect(same(r.oldest, {0, 0}) && same(r.latest, {0, 0}) && same(r.next, {0, 0}),
           "empty: markers and next are {0, 0}");
    expect(r.runId == 0xAAAA && r.run == msg::Run::Failed, "read leaves runId and run alone");
    r = read(ring, {3, 9});
    expect(r.count == 0 && r.flags == 0 && same(r.next, {0, 0}),
           "empty: a cursor from nowhere is brought back to {0, 0}");
}

void capacityLimits() {
    expect(EventRing(1).capacity() == EventRing::kMinCapacity, "capacity is at least the minimum");
    expect(EventRing(1u << 20).capacity() == EventRing::kMaxCapacity, "capacity is at most the maximum");
    expect(EventRing(32).capacity() == 32, "capacity as asked inside the limits");
}

void batchesInOrder() {
    EventRing ring(64);
    ring.startRun();
    fill(ring, 1, 1, 40);
    EventsReply r = read(ring, {1, 1});
    expect(r.count == msg::kEventBatchMax && consecutive(r, {1, 1}), "first batch is entries 1..16");
    expect(r.flags == msg::kEventsMore, "first batch: more, nothing lost");
    expect(same(r.oldest, {1, 1}) && same(r.latest, {1, 40}), "oldest and latest markers");
    expect(same(r.next, {1, 17}), "next is one past the batch");
    r = read(ring, r.next);
    expect(r.count == 16 && consecutive(r, {1, 17}) && r.flags == msg::kEventsMore, "second batch 17..32");
    r = read(ring, r.next);
    expect(r.count == 8 && consecutive(r, {1, 33}) && r.flags == 0, "last batch 33..40, no more");
    expect(same(r.next, {1, 41}), "next is one past latest at the end");
    r = read(ring, r.next);
    expect(r.count == 0 && r.flags == 0 && same(r.next, {1, 41}), "caught up: empty reply, cursor kept");
    fill(ring, 1, 41, 1);
    r = read(ring, {1, 41});
    expect(r.count == 1 && consecutive(r, {1, 41}), "the kept cursor gets the next entry");
}

void fromOldest() {
    EventRing ring(32);
    ring.startRun();
    fill(ring, 1, 1, 50);  // 1..18 overwritten
    const EventsReply r = read(ring, {0, 0});
    expect(r.count == 16 && consecutive(r, {1, 19}), "{0, 0} starts at the oldest held entry");
    expect(r.flags == msg::kEventsMore, "{0, 0} reports no loss");
    expect(same(r.oldest, {1, 19}) && same(r.latest, {1, 50}), "markers after a wrap");
}

void wrapWithLoss() {
    EventRing ring(32);
    ring.startRun();
    fill(ring, 1, 1, 10);
    EventsReply r = read(ring, {1, 1});
    expect(r.count == 10 && same(r.next, {1, 11}), "reader caught up at 11");
    fill(ring, 1, 11, 50);  // now 1..60, held 29..60
    r = read(ring, {1, 11});
    expect((r.flags & msg::kEventsLost) != 0, "loss flagged for a cursor inside the overwritten range");
    expect(same(r.lostFirst, {1, 11}) && same(r.lostLast, {1, 28}), "lost range is exactly 11..28");
    expect(r.count == 16 && consecutive(r, {1, 29}), "the batch starts right after the lost range");
    expect(r.lostLast.seq + 1 == r.events[0].at.seq, "lostLast + 1 is the first entry returned");
    r = read(ring, r.next);
    expect((r.flags & msg::kEventsLost) == 0 && consecutive(r, {1, 45}) && r.count == 16,
           "the following batch has no loss flag");

    // Exactly at the edge: the oldest held entry is not lost, the one before it is.
    r = read(ring, {1, 29});
    expect((r.flags & msg::kEventsLost) == 0 && consecutive(r, {1, 29}), "cursor at the oldest held: no loss");
    r = read(ring, {1, 28});
    expect((r.flags & msg::kEventsLost) != 0 && same(r.lostFirst, {1, 28}) && same(r.lostLast, {1, 28}),
           "cursor one before the oldest held: one entry lost");
}

void noLossWhenCaughtUpBeforeTheWrap() {
    EventRing ring(32);
    ring.startRun();
    fill(ring, 1, 1, 30);
    EventsReply r = read(ring, {1, 17});
    expect(r.count == 14 && same(r.next, {1, 31}), "reader at 31");
    fill(ring, 1, 31, 20);  // 1..18 overwritten, all before the reader's cursor
    r = read(ring, {1, 31});
    expect((r.flags & msg::kEventsLost) == 0, "overwritten entries were all read: no loss flag");
    expect(r.count == 16 && consecutive(r, {1, 31}), "the reader continues at 31");
}

void olderRunCursor() {
    EventRing ring(32);
    ring.startRun();
    fill(ring, 1, 1, 10);
    EventsReply r = read(ring, {1, 1});
    expect(r.count == 10, "run 1 read to entry 10");
    const EventCursor saved{1, 8};
    ring.startRun();
    fill(ring, 2, 1, 5);
    r = read(ring, saved);
    expect(r.count == 8 && r.flags == 0, "run-1 cursor: rest of run 1 and all of run 2, no loss");
    expect(same(r.events[0].at, {1, 8}) && same(r.events[2].at, {1, 10}) && same(r.events[3].at, {2, 1}) &&
               same(r.events[7].at, {2, 5}),
           "run 2 follows run 1 from sequence number 1");
    expect(same(r.next, {2, 6}), "next moved into run 2");
    r = read(ring, {1, 11});
    expect(r.count == 5 && r.flags == 0 && same(r.events[0].at, {2, 1}),
           "cursor one past the end of run 1 continues with run 2");
    r = read(ring, {1, 4000});
    expect(r.count == 5 && r.flags == 0 && same(r.events[0].at, {2, 1}),
           "cursor far past the end of run 1 continues with run 2");

    fill(ring, 2, 6, 40);  // 55 pushed: run 1 and run 2 up to 13 overwritten
    r = read(ring, saved);
    expect((r.flags & msg::kEventsLost) != 0 && same(r.lostFirst, saved) && same(r.lostLast, {2, 13}),
           "run-1 cursor after the wrap: lost from the cursor to the newest overwritten entry");
    expect(r.count == 16 && consecutive(r, {2, 14}), "then run 2 from the oldest held entry");
    r = read(ring, {2, 14});
    expect((r.flags & msg::kEventsLost) == 0, "a run-2 cursor at the oldest held entry lost nothing");
}

void cursorBeyondLatest() {
    EventRing ring(32);
    ring.startRun();
    fill(ring, 1, 1, 5);
    EventsReply r = read(ring, {1, 90});
    expect(r.count == 0 && r.flags == 0 && same(r.next, {1, 6}), "beyond latest in the same run: next is one past latest");
    r = read(ring, {7, 1});
    expect(r.count == 0 && r.flags == 0 && same(r.next, {1, 6}), "a run that does not exist yet: next is one past latest");
    r = read(ring, {1, 6});
    expect(r.count == 0 && same(r.next, {1, 6}), "exactly one past latest is kept");
}

void entriesOutsideARun() {
    EventRing ring(32);
    fill(ring, 0, 1, 3);  // refusals before the first run carry run id 0
    ring.startRun();
    fill(ring, 1, 1, 2);
    const EventsReply r = read(ring, {0, 1});
    expect(r.count == 5 && same(r.events[2].at, {0, 3}) && same(r.events[3].at, {1, 1}),
           "entries before the first run are run 0, then run 1 starts at 1");
}

}  // namespace

int main() {
    emptyRing();
    capacityLimits();
    batchesInOrder();
    fromOldest();
    wrapWithLoss();
    noLossWhenCaughtUpBeforeTheWrap();
    olderRunCursor();
    cursorBeyondLatest();
    entriesOutsideARun();
    if (failures != 0) {
        printf("event ring: %d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("event ring: %d checks passed\n", checks);
    return 0;
}
