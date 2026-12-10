// Host tests for the supervisor's receipt registry (supervisor/receipts.cpp): register,
// find, use once, the oldest evicted at capacity, emptying, ids never repeated, the end of
// the id counter.
//
//   receipts_test
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdio>
#include <limits>
#include <string>

#include "../common/params.h"
#include "../supervisor/receipts.h"

using namespace steadyhand;
using rc::ReceiptEntry;
using rc::Receipts;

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

constexpr std::uint64_t kCap = Receipts::kCapacity;
static_assert(Receipts::kCapacity == params::receiptCapacity);
static_assert(Receipts::kCapacity >= 2);

void registerAndFind() {
    Receipts r;
    expect(r.size() == 0 && !r.exhausted(), "new: empty, counter not at its end");
    expect(r.find(0) == nullptr && r.find(1) == nullptr, "new: nothing is found, id 0 neither");

    const std::uint64_t a = r.add(40, 1000);
    const std::uint64_t b = r.add(41, 2000);
    expect(a == 1 && b == 2, "register: ids count up from 1");
    expect(r.size() == 2, "register: two entries held");
    const ReceiptEntry* ea = r.find(a);
    const ReceiptEntry* eb = r.find(b);
    expect(ea != nullptr && ea->id == a && ea->lastHop == 40 && ea->newestNs == 1000 && !ea->used,
           "find: the first entry as registered, unused");
    expect(eb != nullptr && eb->id == b && eb->lastHop == 41 && eb->newestNs == 2000 && !eb->used,
           "find: the second entry as registered, unused");
    expect(r.find(3) == nullptr, "find: an id not yet handed out is not found");
    expect(r.find(0) == nullptr, "find: id 0 is never found");
}

void useOnce() {
    Receipts r;
    const std::uint64_t a = r.add(40, 1000);
    const std::uint64_t b = r.add(41, 2000);
    r.find(a)->used = true;
    expect(r.find(a) != nullptr && r.find(a)->used, "use: the mark stays on the entry");
    expect(r.find(b) != nullptr && !r.find(b)->used, "use: the other entry is untouched");
    expect(r.size() == 2, "use: a used entry stays held");
}

void eviction() {
    Receipts r;
    for (std::uint64_t i = 1; i <= kCap; ++i) r.add(100 + i, 10 * i);
    expect(r.size() == kCap, "capacity: full after receiptCapacity registrations");
    bool all = true;
    for (std::uint64_t i = 1; i <= kCap; ++i) all = all && r.find(i) != nullptr && r.find(i)->lastHop == 100 + i;
    expect(all, "capacity: every one of them is found");

    r.find(1)->used = true;
    const std::uint64_t next = r.add(500, 5000);
    expect(next == kCap + 1, "eviction: the new id goes on counting");
    expect(r.size() == kCap, "eviction: still receiptCapacity entries");
    expect(r.find(1) == nullptr, "eviction: the oldest id is unknown now");
    expect(r.find(2) != nullptr && r.find(2)->lastHop == 102, "eviction: the second oldest is still held");
    expect(r.find(next) != nullptr && r.find(next)->lastHop == 500 && !r.find(next)->used,
           "eviction: the new entry is held, unused (the evicted one's mark is not inherited)");

    // Deterministic: one more evicts id 2, an unused one, and nothing else.
    r.add(501, 5001);
    expect(r.find(2) == nullptr && r.find(3) != nullptr, "eviction: next the second oldest, used or not");

    // Twice around: only the newest receiptCapacity ids remain, in order.
    for (std::uint64_t i = 0; i < 2 * kCap; ++i) r.add(600 + i, 6000 + i);
    const std::uint64_t newest = kCap + 2 + 2 * kCap;
    bool held = true;
    for (std::uint64_t id = newest - kCap + 1; id <= newest; ++id) held = held && r.find(id) != nullptr;
    expect(held && r.find(newest - kCap) == nullptr && r.size() == kCap,
           "eviction: after two more rounds exactly the newest receiptCapacity ids are held");
}

void emptying() {
    Receipts r;
    const std::uint64_t a = r.add(40, 1000);
    const std::uint64_t b = r.add(41, 2000);
    r.clear();
    expect(r.size() == 0, "clear: empty");
    expect(r.find(a) == nullptr && r.find(b) == nullptr, "clear: the old ids are unknown");
    const std::uint64_t c = r.add(42, 3000);
    expect(c == b + 1, "clear: ids are not reused, the counter goes on");
    expect(r.find(c) != nullptr && r.find(c)->lastHop == 42 && r.size() == 1, "clear: registering works again");
    expect(r.find(a) == nullptr, "clear: an old id stays unknown after a new registration");

    // Clearing a full, wrapped registry leaves nothing behind.
    for (std::uint64_t i = 0; i < kCap + 3; ++i) r.add(50 + i, 4000);
    r.clear();
    bool none = true;
    for (std::uint64_t id = 0; id <= c + kCap + 3; ++id) none = none && r.find(id) == nullptr;
    expect(none && r.size() == 0, "clear: a wrapped registry is empty too");
}

void idsNeverRepeat() {
    Receipts r;
    std::uint64_t last = 0;
    bool rising = true;
    for (std::uint64_t i = 0; i < 5 * kCap; ++i) {
        if (i % 7 == 3) r.clear();
        const std::uint64_t id = r.add(i, i);
        rising = rising && id > last;
        last = id;
    }
    expect(rising && last == 5 * kCap, "ids: strictly rising across evictions and clears");
}

void counterEnd() {
    const std::uint64_t top = std::numeric_limits<std::uint64_t>::max();
    Receipts r;
    r.add(1, 1);
    r.setNextId(top);
    expect(!r.exhausted(), "counter: the largest id is still to be handed out");
    const std::uint64_t id = r.add(2, 2);
    expect(id == top && r.find(top) != nullptr, "counter: the largest id is handed out and held");
    expect(r.exhausted(), "counter: at its end after the largest id");
    expect(r.add(3, 3) == 0, "counter: no id after the end");
    expect(r.size() == 2 && r.find(1) != nullptr && r.find(top) != nullptr,
           "counter: a refused registration stores and evicts nothing");
    r.clear();
    expect(r.exhausted() && r.add(4, 4) == 0 && r.size() == 0, "counter: clearing does not restart it");
}

}  // namespace

int main() {
    registerAndFind();
    useOnce();
    eviction();
    emptying();
    idsNeverRepeat();
    counterEnd();
    if (failures != 0) {
        printf("receipts_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("receipts_test: %d expectation(s) hold\n", checks);
    return 0;
}
