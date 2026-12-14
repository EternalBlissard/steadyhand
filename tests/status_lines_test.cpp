// Host tests for the launcher's status lines (launcher/status_lines.cpp): the exact text of
// both lines, the largest possible line, and the hand-over whose loop side never waits.
// The writer thread and the real stdout are tried in the guest by hand (launcher -s).
//
//   status_lines_test
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

#include "../launcher/status_lines.h"

using namespace steadyhand;
using launch::Handover;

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

std::string statusLine(const msg::StatusReply& r, std::uint64_t ms, std::uint64_t held, std::uint32_t classifier = 1) {
    char buf[launch::kLineMax];
    return std::string(buf, launch::formatStatus(r, ms, held, classifier, buf, sizeof buf));
}

std::string eventsLine(const msg::EventsReply& r, std::uint64_t ms) {
    char buf[launch::kLineMax];
    return std::string(buf, launch::formatEvents(r, ms, buf, sizeof buf));
}

msg::EventEntry entry(std::uint32_t runId, std::uint32_t seq, std::uint32_t tick, msg::EventKind kind,
                      std::uint16_t code, std::uint32_t a, std::uint32_t b) {
    return msg::EventEntry{{runId, seq}, tick, kind, code, a, b};
}

void statusText() {
    msg::StatusReply r{};
    r.runId = 7;
    r.run = msg::Run::Failed;
    r.failReason = msg::FailReason::ForceStale;
    r.mode = 1;
    r.target = 2;
    r.unauthorized = 3;
    expect(statusLine(r, 12345, 4) ==
               "@status {\"v\":1,\"ms\":12345,\"tickMs\":10,\"source\":\"RecordedEmg\",\"runId\":7,\"run\":\"Failed\","
               "\"failReason\":\"ForceStale\",\"mode\":\"HOLD_SAFE\",\"target\":2,\"refused\":3,\"held\":4,"
               "\"classifier\":1}\n",
           "status line of a failed run");
    expect(statusLine(r, 12345, 4, 2).find(",\"held\":4,\"classifier\":2}\n") != std::string::npos,
           "the classifier's number is the line's last key");

    msg::StatusReply first{};
    first.mode = 2;
    expect(statusLine(first, 0, 0, 0) ==
               "@status {\"v\":1,\"ms\":0,\"tickMs\":10,\"source\":\"RecordedEmg\",\"runId\":0,"
               "\"run\":\"WaitingForForce\",\"failReason\":\"None\",\"mode\":\"RELAX_SAFE\",\"target\":0,"
               "\"refused\":0,\"held\":0,\"classifier\":0}\n",
           "status line before the first run and the first classifier");

    const char* const modes[] = {"ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING"};
    for (std::uint8_t m = 0; m < 4; ++m) {
        msg::StatusReply s{};
        s.mode = m;
        expect(statusLine(s, 1, 0).find(std::string("\"mode\":\"") + modes[m] + "\"") != std::string::npos,
               std::string("mode name ") + modes[m]);
    }
    const char* const fails[] = {"None", "ForceStale", "ForceOrder", "ForceTimestamp", "ForceRange", "ForceMalformed"};
    for (std::uint16_t f = 0; f < 6; ++f) {
        msg::StatusReply s{};
        s.failReason = static_cast<msg::FailReason>(f);
        expect(statusLine(s, 1, 0).find(std::string("\"failReason\":\"") + fails[f] + "\"") != std::string::npos,
               std::string("fail reason name ") + fails[f]);
    }

    msg::StatusReply odd{};
    odd.run = static_cast<msg::Run>(9);
    odd.failReason = static_cast<msg::FailReason>(9);
    odd.mode = 9;
    expect(statusLine(odd, 1, 0).find("\"run\":\"?\",\"failReason\":\"?\",\"mode\":\"?\"") != std::string::npos,
           "values outside their enum are written as ?");

    const std::uint32_t m32 = std::numeric_limits<std::uint32_t>::max();
    const std::uint64_t m64 = std::numeric_limits<std::uint64_t>::max();
    msg::StatusReply big{};
    big.runId = big.target = big.unauthorized = m32;
    big.failReason = msg::FailReason::ForceTimestamp;
    big.mode = 3;
    const std::string longest = statusLine(big, m64, m64, m32);
    expect(longest.size() == 263 && longest.size() < launch::kLineMax && longest.back() == '\n',
           "every status field at its largest value: 263 bytes, inside kLineMax (" + std::to_string(longest.size()) + ")");

    char tight[512];
    const std::string exact = statusLine(r, 12345, 4);
    expect(launch::formatStatus(r, 12345, 4, 1, tight, exact.size() + 1) == exact.size(), "a buffer of exactly line + 0 is enough");
    expect(launch::formatStatus(r, 12345, 4, 1, tight, exact.size()) == 0, "one byte less is reported as 0");
}

void eventsText() {
    msg::EventsReply r{};
    r.runId = 7;
    r.run = msg::Run::Running;
    r.flags = msg::kEventsMore;
    r.next = {7, 4};
    r.count = 3;
    r.events[0] = entry(7, 1, 17150, msg::EventKind::RunStarted, 0, 12, 0);
    r.events[1] = entry(7, 2, 17190, msg::EventKind::Step, 3, 2, 3);
    r.events[2] = entry(7, 3, 17204, msg::EventKind::Step, 0xFFFF, 3, 0);
    expect(eventsLine(r, 900) ==
               "@events {\"v\":1,\"ms\":900,\"runId\":7,\"run\":\"Running\",\"more\":true,\"lost\":null,\"next\":[7,4],"
               "\"e\":[[7,1,17150,2,0,12,0],[7,2,17190,1,3,2,3],[7,3,17204,1,65535,3,0]]}\n",
           "events line with three entries");

    msg::EventsReply lost{};
    lost.runId = 8;
    lost.run = msg::Run::Failed;
    lost.flags = msg::kEventsLost;
    lost.lostFirst = {7, 4};
    lost.lostLast = {8, 2};
    lost.next = {8, 3};
    expect(eventsLine(lost, 5) ==
               "@events {\"v\":1,\"ms\":5,\"runId\":8,\"run\":\"Failed\",\"more\":false,\"lost\":[7,4,8,2],\"next\":[8,3],"
               "\"e\":[]}\n",
           "events line with a lost range and no entry");

    const std::uint32_t m32 = std::numeric_limits<std::uint32_t>::max();
    msg::EventsReply big{};
    big.runId = m32;
    big.run = msg::Run::WaitingForForce;
    big.flags = msg::kEventsLost | msg::kEventsMore;
    big.lostFirst = big.lostLast = big.next = {m32, m32};
    big.count = msg::kEventBatchMax;
    for (msg::EventEntry& e : big.events) e = entry(m32, m32, m32, static_cast<msg::EventKind>(0xFFFF), 0xFFFF, m32, m32);
    const std::string longest = eventsLine(big, std::numeric_limits<std::uint64_t>::max());
    expect(longest.size() == 1291 && longest.size() < launch::kLineMax && longest.back() == '\n',
           "a full batch with every field at its largest value: 1291 bytes, inside kLineMax (" +
               std::to_string(longest.size()) + ")");

    char small[128];
    std::memset(small, 0x5A, sizeof small);
    expect(launch::formatEvents(big, 1, small, 64) == 0, "an events line that does not fit is reported as 0");
    bool untouched = true;
    for (std::size_t i = 64; i < sizeof small; ++i) untouched = untouched && small[i] == 0x5A;
    expect(untouched, "and nothing is written past the given size");

    msg::EventsReply tooMany{};
    tooMany.count = msg::kEventBatchMax + 1;
    char buf[launch::kLineMax];
    expect(launch::formatEvents(tooMany, 1, buf, sizeof buf) == 0, "a count above kEventBatchMax gives no line");
}

struct Taken {
    std::string events, status;
};

Taken take(Handover& h) {
    char e[launch::kLineMax], s[launch::kLineMax];
    std::size_t en = 0, sn = 0;
    h.take(e, en, s, sn);
    return {std::string(e, en), std::string(s, sn)};
}

void handOver() {
    static Handover h;
    Taken t = take(h);
    expect(t.events.empty() && t.status.empty(), "nothing to take at the start");

    expect(h.putStatus("s1\n", 3) && h.putStatus("s22\n", 4) && h.putStatus("s3\n", 3), "three status lines put");
    t = take(h);
    expect(t.status == "s3\n" && t.events.empty(), "the newest status line is the one taken");
    t = take(h);
    expect(t.status.empty(), "taking empties the status slot");

    expect(h.eventsReady(), "ready for an event read while the slot is empty");
    h.putEvents("e1\n", 3);
    expect(!h.eventsReady() && !h.eventsReady(), "not ready while a line is in the slot");
    expect(h.held == 2, "both refusals are counted as held");
    expect(h.putStatus("s4\n", 3), "a status line is still taken meanwhile");
    t = take(h);
    expect(t.events == "e1\n" && t.status == "s4\n", "the writer takes both lines");
    expect(h.eventsReady() && h.held == 2, "ready again once the writer took the line");

    // Another holder has the lock, as the writer does while it copies. trylock on a mutex
    // this thread holds itself fails the same way, so no second thread is needed.
    pthread_mutex_lock(&h.lock);
    expect(!h.putStatus("s5\n", 3), "putStatus while the lock is taken returns false at once");
    expect(!h.eventsReady() && h.held == 3, "eventsReady while the lock is taken returns false at once and counts");
    h.putEvents("e2\n", 3);
    expect(h.eventsLen == 0 && h.statusLen == 0 && h.waitingLen == 3, "putEvents returns at once; the line waits on the loop's side");
    pthread_mutex_unlock(&h.lock);

    expect(!h.eventsReady() && h.held == 4, "the waiting line moves into the slot; no read in that loop");
    expect(h.waitingLen == 0 && h.eventsLen == 3, "it is in the slot now");
    t = take(h);
    expect(t.events == "e2\n", "and reaches the writer: no events line is lost");
    expect(h.eventsReady(), "ready after that");

    char full[launch::kLineMax];
    std::memset(full, 'x', sizeof full);
    full[sizeof full - 1] = '\n';
    h.putEvents(full, sizeof full);
    expect(h.putStatus(full, sizeof full), "lines of kLineMax bytes fit both slots");
    t = take(h);
    expect(t.events.size() == launch::kLineMax && t.status.size() == launch::kLineMax && t.events == std::string(full, sizeof full),
           "and come out whole");
}

}  // namespace

int main() {
    statusText();
    eventsText();
    handOver();
    if (failures != 0) {
        printf("status_lines_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("status_lines_test: %d expectation(s) hold\n", checks);
    return 0;
}
