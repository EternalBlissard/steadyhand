// Source receipts: the supervisor's private registry of the windows the source registered.
//
// A fixed array of params::receiptCapacity entries, oldest first. When it is full a new
// receipt takes the place of the oldest one, used or not. Ids count up from 1 for the
// lifetime of the registry and are never handed out twice, also not after clear(): a
// command that cites a receipt of an earlier run or session finds nothing.
//
// No allocation and no clock. The registry only stores; whether a receipt is too old or a
// window is later than the one before is decided by the run control (run_control.cpp),
// which gets `now` as an argument.
//
// Plain C++ with no operating-system calls; tested on the host (tests/receipts_test.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

#include "../common/params.h"

namespace steadyhand::rc {

struct ReceiptEntry {
    std::uint64_t id = 0;        // never 0 in a stored entry
    std::uint64_t lastHop = 0;   // global number of the window's newest hop
    std::uint64_t newestNs = 0;  // when that hop's last sample was produced
    bool used = false;           // cited by one authenticated command attempt
};

class Receipts {
public:
    static constexpr std::size_t kCapacity = params::receiptCapacity;

    // Stores one receipt and returns its id; evicts the oldest entry when full.
    // Returns 0 and stores nothing once the id counter has reached its end.
    std::uint64_t add(std::uint64_t lastHop, std::uint64_t newestNs);

    // The stored entry with this id, or nullptr. Id 0 is never found.
    ReceiptEntry* find(std::uint64_t id);

    // Drops every entry. The id counter goes on.
    void clear();

    std::size_t size() const { return count_; }
    // The id of the entry stored last, or 0 when nothing is stored. For the log only.
    std::uint64_t newestId() const { return count_ == 0 ? 0 : nextId_ - 1; }
    bool exhausted() const { return nextId_ == 0; }

    // For tests of the counter's end only: the id the next add() hands out.
    void setNextId(std::uint64_t id) { nextId_ = id; }

private:
    ReceiptEntry entries_[kCapacity]{};
    std::size_t first_ = 0;  // index of the oldest entry
    std::size_t count_ = 0;
    std::uint64_t nextId_ = 1;  // 0: the counter has ended
};

}  // namespace steadyhand::rc
