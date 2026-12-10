// Source receipts: see receipts.h.
#include "receipts.h"

namespace steadyhand::rc {

std::uint64_t Receipts::add(std::uint64_t lastHop, std::uint64_t newestNs) {
    if (nextId_ == 0) return 0;
    const std::uint64_t id = nextId_;
    ++nextId_;  // after the largest id this wraps to 0, which add() treats as the end

    std::size_t at;
    if (count_ < kCapacity) {
        at = (first_ + count_) % kCapacity;
        ++count_;
    } else {
        at = first_;  // the oldest entry gives way
        first_ = (first_ + 1) % kCapacity;
    }
    entries_[at] = ReceiptEntry{id, lastHop, newestNs, false};
    return id;
}

ReceiptEntry* Receipts::find(std::uint64_t id) {
    if (id == 0) return nullptr;
    for (std::size_t i = 0; i < count_; ++i) {
        ReceiptEntry& e = entries_[(first_ + i) % kCapacity];
        if (e.id == id) return &e;
    }
    return nullptr;
}

void Receipts::clear() {
    first_ = 0;
    count_ = 0;
}

}  // namespace steadyhand::rc
