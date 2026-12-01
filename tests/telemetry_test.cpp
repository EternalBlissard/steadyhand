// Host tests for hand-sim's telemetry (hand-sim/telemetry.cpp): the line's exact text, the
// hand-over slot that never makes the publisher wait, and the -t option's syntax. The
// sender and its socket are tested in the guest (scenarios sim-telemetry and
// sim-telemetry-stalled).
//
//   telemetry_test
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

#include "../hand-sim/telemetry.h"

using namespace steadyhand;
using sim::Slot;
using sim::Snapshot;
using sim::Target;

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

std::string line(const Snapshot& s) {
    char buf[sim::kLineMax];
    const std::size_t n = sim::formatLine(s, buf, sizeof buf);
    return std::string(buf, n);
}

Snapshot grip() {
    Snapshot s;
    s.sampleSeq = 412;
    s.timestampNs = 98765432100ull;
    s.runId = 1;
    s.run = msg::Run::Running;
    s.generation = 377;
    s.runEcho = 1;
    const std::uint32_t joints[5] = {540, 600, 600, 600, 560};
    for (int i = 0; i < 5; ++i) {
        s.joints[i] = joints[i];
        s.targets[i] = 900;
    }
    s.force = 160;
    s.limit = 400;
    s.driven = true;
    s.hasObject = true;
    s.contact = 500;
    s.skipped = 2;
    s.refused = 0;
    return s;
}

void lines() {
    expect(line(grip()) ==
               "{\"v\":1,\"seq\":412,\"tNs\":98765432100,\"runId\":1,\"run\":\"Running\",\"gen\":377,\"echo\":1,"
               "\"joints\":[540,600,600,600,560],\"targets\":[900,900,900,900,900],\"force\":160,\"limit\":400,"
               "\"driven\":true,\"object\":500,\"skipped\":2,\"refused\":0}\n",
           "line of a driven grip");

    Snapshot empty = grip();
    empty.hasObject = false;
    empty.force = 0;
    for (std::uint32_t& j : empty.joints) j = 900;
    empty.run = msg::Run::Failed;
    empty.driven = false;
    empty.limit = 0;
    empty.refused = 7;
    expect(line(empty) ==
               "{\"v\":1,\"seq\":412,\"tNs\":98765432100,\"runId\":1,\"run\":\"Failed\",\"gen\":377,\"echo\":1,"
               "\"joints\":[900,900,900,900,900],\"targets\":[900,900,900,900,900],\"force\":0,\"limit\":0,"
               "\"driven\":false,\"object\":null,\"skipped\":2,\"refused\":7}\n",
           "line of an empty hand: object null");

    Snapshot first;  // before any reply: only the sample's own numbers are set
    first.sampleSeq = 1;
    first.timestampNs = 5;
    first.contact = 500;
    expect(line(first) ==
               "{\"v\":1,\"seq\":1,\"tNs\":5,\"runId\":0,\"run\":\"Waiting\",\"gen\":0,\"echo\":0,"
               "\"joints\":[0,0,0,0,0],\"targets\":[0,0,0,0,0],\"force\":0,\"limit\":0,"
               "\"driven\":false,\"object\":500,\"skipped\":0,\"refused\":0}\n",
           "line before any reply");

    Snapshot big;
    const std::uint32_t m32 = std::numeric_limits<std::uint32_t>::max();
    const std::uint64_t m64 = std::numeric_limits<std::uint64_t>::max();
    big.sampleSeq = big.runId = big.generation = big.runEcho = big.force = big.limit = big.contact = m32;
    big.timestampNs = big.skipped = big.refused = m64;
    big.run = msg::Run::Running;
    for (int i = 0; i < 5; ++i) big.joints[i] = big.targets[i] = m32;
    const std::string longest = line(big);
    expect(longest.size() == 390 && longest.size() < sim::kLineMax && longest.back() == '\n',
           "every field at its largest value: 390 bytes, inside kLineMax (" + std::to_string(longest.size()) + ")");

    // A buffer that is too small gets no line and no byte beyond its end.
    char small[64];
    std::memset(small, 0x5A, sizeof small);
    expect(sim::formatLine(big, small, 32) == 0, "a line that does not fit is reported as 0");
    bool untouched = true;
    for (std::size_t i = 32; i < sizeof small; ++i) untouched = untouched && small[i] == 0x5A;
    expect(untouched, "and nothing is written past the given size");
    const std::string exact = line(grip());
    char tight[512];
    expect(sim::formatLine(grip(), tight, exact.size() + 1) == exact.size(), "a buffer of exactly line + 0 is enough");
    expect(sim::formatLine(grip(), tight, exact.size()) == 0, "one byte less is not");
}

void handOver() {
    Slot slot;
    Snapshot out;
    out.sampleSeq = 99;
    expect(!slot.take(out) && out.sampleSeq == 99, "nothing to take before the first publish");

    Snapshot s = grip();
    s.sampleSeq = 1;
    expect(slot.publish(s), "publish into a free slot");
    s.sampleSeq = 2;
    slot.publish(s);
    s.sampleSeq = 3;
    slot.publish(s);
    expect(slot.take(out) && out.sampleSeq == 3, "newest of three publishes is the one taken");
    expect(slot.take(out) && out.sampleSeq == 3, "taking does not empty the slot");
    expect(out.skipped == 0 && slot.skipped == 0, "nothing skipped so far");

    // Another holder has the lock, as the sender does while it copies. trylock on a mutex
    // this thread holds itself fails the same way, so no second thread is needed.
    pthread_mutex_lock(&slot.lock);
    s.sampleSeq = 4;
    expect(!slot.publish(s), "publish while the lock is taken returns false at once");
    s.sampleSeq = 5;
    expect(!slot.publish(s), "and again");
    expect(slot.newest.sampleSeq == 3 && slot.filled, "the slot is unchanged");
    expect(slot.skipped == 2, "both are counted as skipped");
    pthread_mutex_unlock(&slot.lock);

    s.sampleSeq = 6;
    s.skipped = 1000;  // whatever the caller put there is replaced
    expect(slot.publish(s), "publish works again once the lock is free");
    expect(slot.take(out) && out.sampleSeq == 6 && out.skipped == 2, "the next snapshot carries the skipped count");
}

bool parses(const char* text, Target* t = nullptr) {
    Target local;
    return sim::parseTarget(text, t != nullptr ? *t : local);
}

void targets() {
    Target t;
    expect(parses("10.0.2.2:9200", &t) && t.ip[0] == 10 && t.ip[1] == 0 && t.ip[2] == 2 && t.ip[3] == 2 && t.port == 9200,
           "10.0.2.2:9200");
    expect(parses("255.255.255.255:65535", &t) && t.ip[3] == 255 && t.port == 65535, "largest address and port");
    expect(parses("127.0.0.1:1"), "port 1");
    Target kept;
    kept.port = 77;
    const char* const bad[] = {"",          "host:9200",       "localhost:9200", "10.0.2.2",      "10.0.2.2:",
                               "10.0.2.2:0", "10.0.2.2:65536", "10.0.2:9200",    "10.0.2.2.2:9200", "256.0.2.2:9200",
                               "10.0.2.2:92x", " 10.0.2.2:9200", "10.0.2.2:9200 ", "10.0.2.2:-1",    "10..2.2:9200",
                               "10.0.2.2:000001", "-1.0.2.2:9200", "10.0.2.2:9200:1", ":9200"};
    for (const char* text : bad) expect(!sim::parseTarget(text, kept), std::string("refused: '") + text + "'");
    expect(!sim::parseTarget(nullptr, kept), "refused: no text");
    expect(kept.port == 77, "a refused text leaves the target as it was");
}

}  // namespace

int main() {
    lines();
    handOver();
    targets();
    if (failures != 0) {
        printf("telemetry_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("telemetry_test: %d expectation(s) hold\n", checks);
    return 0;
}
