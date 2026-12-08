// Host tests for the replay behind /dev/emg (emg-resmgr/replay.cpp): the hop schedule, where
// an open starts, what a slow reader loses, joins, wraps and rewinds, and which files and
// joins are refused.
//
//   emg_replay_test                        run the tests
//   emg_replay_test --dump <file.emg> <n>  print the file's header and b(0..n), for
//                                          tests/test_emg_stream_parity.py
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../common/emg_stream.h"
#include "../emg-resmgr/replay.h"

using namespace steadyhand;
using emg::boundary;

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

std::string n(std::uint64_t v) { return std::to_string(v); }

const std::uint32_t kRate = 2048;

emg::FileHeader header(std::uint64_t nSamples, std::uint32_t rate = kRate) {
    emg::FileHeader h;
    h.nChannels = 8;
    h.rate = rate;
    h.scaleMv = 5e-4;
    h.nSamples = nSamples;
    return h;
}

emg::Replay replay(std::uint64_t nSamples, std::vector<std::uint64_t> joins = {}, std::size_t ring = 8) {
    emg::Replay r;
    const std::string err = emg::init(r, header(nSamples), std::move(joins), ring);
    expect(err.empty(), "init: accepted (" + err + ")");
    return r;
}

void schedule() {
    const std::uint32_t want[] = {102, 102, 103, 102, 103};
    for (int k = 1; k <= 5; ++k)
        expect(boundary(k, kRate) - boundary(k - 1, kRate) == want[k - 1],
               "schedule: hop " + n(k) + " has " + n(want[k - 1]) + " samples");
    expect(boundary(0, kRate) == 0 && boundary(20, kRate) == 2048, "schedule: b(0) = 0 and b(20) = 2048");
    expect(boundary(5, kRate) == 512 && emg::alignSamples(kRate) == 512, "schedule: 5 hops are 512 samples");
    bool noDrift = true, sizes = true;
    for (std::uint64_t k = 1; k <= 100000; ++k) {
        const std::uint64_t len = boundary(k, kRate) - boundary(k - 1, kRate);
        if (len != 102 && len != 103) sizes = false;
        if (k % 20 == 0 && boundary(k, kRate) != k / 20 * 2048) noDrift = false;
        if (boundary(k + 5, kRate) != boundary(k, kRate) + 512) noDrift = false;
    }
    expect(sizes, "schedule: every hop up to 100000 has 102 or 103 samples");
    expect(noDrift, "schedule: no drift, and b(k + 5) = b(k) + 512 for every k");
    expect(emg::maxHopSamples(kRate) == 103 && emg::maxHopSamples(1000) == 50 && emg::alignSamples(1000) == 50,
           "schedule: longest hop 103 at 2048 Hz; 50 at 1000 Hz, where every hop is aligned");
    expect(emg::maxRecordBytes(kRate, 8) == 56 + 103 * 8 * 2, "record: largest record at 8 channels");
}

void hops() {
    emg::Replay r = replay(7680);
    emg::advance(r, 101, 1000);
    expect(r.hopsDone == 0, "advance: 101 samples complete no hop");
    emg::advance(r, 102, 2000);
    expect(r.hopsDone == 1, "advance: 102 samples complete hop 1");
    emg::advance(r, 50, 3000);
    expect(r.head == 102 && r.hopsDone == 1, "advance: a smaller total changes nothing");
    emg::advance(r, 512, 4000);
    expect(r.hopsDone == 5 && r.sourcePos == 512, "advance: one call can complete several hops");
    emg::Cursor c;
    c.next = 1;
    bool ok = true;
    for (std::uint64_t k = 1; k <= 5; ++k) {
        const emg::HopMeta* m = emg::nextHop(r, c);
        if (m == nullptr || m->hop != k || m->firstSample != boundary(k - 1, kRate) ||
            m->nSamples != boundary(k, kRate) - boundary(k - 1, kRate) || m->sourceIndex != m->firstSample ||
            m->completedNs != (k == 1 ? 2000u : 4000u) || m->flags != (k == 1 ? emg::kSegmentStart : 0u))
            ok = false;
    }
    expect(ok, "hops 1..5: numbers, first samples, lengths, source positions, times; only hop 1 starts a segment");
    expect(emg::nextHop(r, c) == nullptr && c.next == 6 && c.overruns == 0, "read at the head: nothing ready, nothing lost");

    const emg::HopMeta m = r.ring[5 % r.ring.size()];
    c.overruns = 3;
    const emg::HopHeader h = emg::makeHeader(r, m, c);
    expect(h.magic == emg::kHopMagic && h.hop == 5 && h.firstSample == 409 && h.sourceIndex == 409 &&
               h.nSamples == 103 && h.nChannels == 8 && h.overruns == 3 && h.completedNs == 4000 && h.reserved == 0 &&
               h.pad == 0,
           "header: carries the hop and the cursor's overrun count");
    const emg::Info i = emg::makeInfo(r, c);
    expect(i.headSample == 512 && i.rate == kRate && i.nChannels == 8 && i.scaleMv == 5e-4 && i.loops == 0,
           "info: head, rate, channels, scale");
}

void opening() {
    {
        emg::Replay r = replay(7680);
        emg::Cursor c = emg::openCursor(r);
        expect(c.next == 1 && c.openHead == 0, "open at sample 0: hop 1");
    }
    {   // inside hop 4 (samples 307..408): the rest of hop 4 is skipped
        emg::Replay r = replay(7680);
        emg::advance(r, 350, 1);
        emg::Cursor c = emg::openCursor(r);
        expect(c.next == 5 && c.openHead == 350, "open mid-hop: the next hop (5), head recorded");
        expect(emg::nextHop(r, c) == nullptr, "open mid-hop: nothing to read yet");
        emg::advance(r, 409, 2);
        expect(emg::nextHop(r, c) == nullptr, "open mid-hop: the hop under way at open is never returned");
        emg::advance(r, 512, 3);
        const emg::HopMeta* m = emg::nextHop(r, c);
        expect(m != nullptr && m->hop == 5 && m->firstSample == 409 && m->firstSample >= c.openHead &&
                   m->firstSample - c.openHead < 103,
               "open mid-hop: first hop read starts at or after the head, less than one hop later");
    }
    {   // exactly on b(3) = 307: hop 4 starts there
        emg::Replay r = replay(7680);
        emg::advance(r, 307, 1);
        emg::Cursor c = emg::openCursor(r);
        expect(c.next == 4 && c.openHead == 307, "open on a boundary: the hop that starts there (4)");
        emg::advance(r, 409, 2);
        const emg::HopMeta* m = emg::nextHop(r, c);
        expect(m != nullptr && m->hop == 4 && m->firstSample == 307, "open on a boundary: hop 4 is the first read");
    }
    {   // hops completed before the open are never returned, however many the ring holds
        emg::Replay r = replay(7680);
        emg::advance(r, 2048, 1);
        emg::Cursor c = emg::openCursor(r);
        expect(c.next == 21 && emg::nextHop(r, c) == nullptr && c.overruns == 0,
               "open after 20 hops: the buffered hops are skipped and not counted as lost");
    }
}

void overrun() {
    emg::Replay r = replay(7680, {}, 8);
    emg::Cursor slow = emg::openCursor(r), fast = emg::openCursor(r);
    emg::advance(r, boundary(3, kRate), 1);
    for (int i = 0; i < 3; ++i) {
        emg::nextHop(r, slow);
        emg::nextHop(r, fast);
    }
    emg::advance(r, boundary(11, kRate), 2);  // hops 4..11: exactly the ring
    const emg::HopMeta* m = emg::nextHop(r, slow);
    expect(m != nullptr && m->hop == 4 && slow.overruns == 0, "ring of 8, 8 hops behind: nothing lost");
    emg::advance(r, boundary(23, kRate), 3);  // slow is due hop 5; held are 16..23
    m = emg::nextHop(r, slow);
    expect(m != nullptr && m->hop == 16 && slow.overruns == 11 && r.overrunsTotal == 11,
           "20 hops behind: moved to the oldest hop held (16), 11 hops counted as lost");
    bool ok = true;
    for (std::uint64_t k = 17; k <= 23; ++k) {
        m = emg::nextHop(r, slow);
        if (m == nullptr || m->hop != k || m->firstSample != boundary(k - 1, kRate) || slow.overruns != 11) ok = false;
    }
    expect(ok && emg::nextHop(r, slow) == nullptr, "after the overrun: hops 17..23 in order, count unchanged, then the head");
    m = emg::nextHop(r, fast);  // fast read 1..3 and is due 4
    expect(m != nullptr && m->hop == 16 && fast.overruns == 12 && r.overrunsTotal == 23,
           "a second open has its own count; the total adds both");

    emg::Replay one = replay(7680, {}, 1);
    emg::Cursor c = emg::openCursor(one);
    emg::advance(one, boundary(3, kRate), 1);
    m = emg::nextHop(one, c);
    expect(m != nullptr && m->hop == 3 && c.overruns == 2, "ring of 1: only the newest hop is held");
}

void sources() {
    emg::Replay r = replay(7680, {5120, 2560}, 200);
    emg::Cursor c = emg::openCursor(r);
    emg::advance(r, boundary(160, kRate), 1);
    bool ok = true, crosses = false;
    std::vector<std::uint64_t> starts;
    std::uint64_t expectSource = 0;
    for (std::uint64_t k = 1; k <= 160; ++k) {
        const emg::HopMeta* m = emg::nextHop(r, c);
        if (m == nullptr || m->sourceIndex != expectSource) {
            ok = false;
            break;
        }
        if ((m->flags & emg::kSegmentStart) != 0) starts.push_back(k);
        const bool atStart = m->sourceIndex % 2560 == 0;
        if (atStart != ((m->flags & emg::kSegmentStart) != 0)) ok = false;
        if (m->sourceIndex / 2560 != (m->sourceIndex + m->nSamples - 1) / 2560) crosses = true;
        expectSource = (expectSource + m->nSamples) % 7680;
    }
    expect(ok, "joins and wraps: source position follows the file modulo its length; flag exactly at 0, 2560, 5120");
    expect(!crosses, "joins and wraps: no hop crosses a join or the end of the file");
    expect(starts == std::vector<std::uint64_t>({1, 26, 51, 76, 101, 126, 151}),
           "joins and wraps: segment starts at hops 1, 26, 51, 76, 101, 126, 151");
    expect(r.loops == 2, "joins and wraps: two wraps counted in 160 hops");

    // A rewind waits for a boundary that is a multiple of 512 samples (b(5), b(10), ...).
    // Inside hop 8: hops 9 and 10 run on, hop 11 starts at 0, numbers continue.
    bool phase = true;  // firstSample % 512 == sourceIndex % 512, over every hop of every case
    const auto onPhase = [](const emg::HopMeta& h) { return h.firstSample % 512 == h.sourceIndex % 512; };
    emg::Replay w = replay(7680, {2560, 5120}, 200);
    emg::Cursor wc = emg::openCursor(w);
    emg::advance(w, boundary(7, kRate) + 10, 1);
    emg::rewind(w);
    emg::advance(w, boundary(40, kRate), 2);
    ok = true;
    std::vector<std::uint64_t> flagged;
    for (std::uint64_t k = 1; k <= 40; ++k) {
        const emg::HopMeta* m = emg::nextHop(w, wc);
        if (m == nullptr || m->hop != k || m->firstSample != boundary(k - 1, kRate)) ok = false;
        if (m != nullptr && k <= 10 && m->sourceIndex != m->firstSample) ok = false;
        if (m != nullptr && k >= 11 && m->sourceIndex != m->firstSample - boundary(10, kRate)) ok = false;
        if (m != nullptr && (m->flags & emg::kSegmentStart) != 0) flagged.push_back(k);
        if (m != nullptr && !onPhase(*m)) phase = false;
    }
    expect(ok, "rewind mid-hop: hop and sample numbers continue; hops 9 and 10 run on, source restarts at 0 with hop 11");
    expect(flagged == std::vector<std::uint64_t>({1, 11, 36}),
           "rewind mid-hop: segment starts at hop 11 (rewind) and hop 36 (join at 2560, still on a hop boundary)");

    // On a boundary that is not a multiple of 512 (b(3) = 307): hops 4 and 5 run on.
    emg::Replay b = replay(7680, {2560}, 200);
    emg::Cursor bc = emg::openCursor(b);
    emg::advance(b, boundary(3, kRate), 1);
    emg::rewind(b);
    emg::advance(b, boundary(7, kRate), 2);
    const std::uint64_t wantSource[] = {0, 102, 204, 307, 409, 0, 102};
    ok = true;
    for (std::uint64_t k = 1; k <= 7; ++k) {
        const emg::HopMeta* m = emg::nextHop(b, bc);
        if (m == nullptr || m->hop != k || m->sourceIndex != wantSource[k - 1] ||
            m->flags != (k == 1 || k == 6 ? emg::kSegmentStart : 0u))
            ok = false;
        if (m != nullptr && !onPhase(*m)) phase = false;
    }
    expect(ok, "rewind on b(3): hops 4 and 5 run on (source 307, 409), hop 6 at source 0 with the flag, hop 7 at 102 without");

    // On a boundary that is a multiple of 512 (b(5)): at once.
    emg::Replay a = replay(7680, {2560}, 200);
    emg::Cursor ac = emg::openCursor(a);
    emg::advance(a, boundary(5, kRate), 1);
    emg::rewind(a);
    expect(!a.rewindPending, "rewind on b(5): nothing is left pending");
    emg::advance(a, boundary(7, kRate), 2);
    const emg::HopMeta* m = nullptr;
    for (int k = 1; k <= 6; ++k) {
        m = emg::nextHop(a, ac);
        if (m != nullptr && !onPhase(*m)) phase = false;
    }
    expect(m != nullptr && m->hop == 6 && m->sourceIndex == 0 && m->flags == emg::kSegmentStart,
           "rewind on b(5): the hop that starts there is at source 0");
    m = emg::nextHop(a, ac);
    expect(m != nullptr && m->hop == 7 && m->sourceIndex == 102 && m->flags == 0, "rewind is applied once");

    // Two rewinds while one is pending: one restart.
    emg::Replay t = replay(7680, {2560}, 200);
    emg::Cursor tc = emg::openCursor(t);
    emg::advance(t, boundary(6, kRate) + 5, 1);
    emg::rewind(t);
    emg::advance(t, boundary(8, kRate) + 5, 2);
    emg::rewind(t);
    emg::advance(t, boundary(30, kRate), 3);
    ok = true;
    flagged.clear();
    for (std::uint64_t k = 1; k <= 30; ++k) {
        const emg::HopMeta* h = emg::nextHop(t, tc);
        if (h == nullptr || h->sourceIndex != h->firstSample - (k >= 11 ? boundary(10, kRate) : 0)) ok = false;
        if (h != nullptr && (h->flags & emg::kSegmentStart) != 0) flagged.push_back(k);
        if (h != nullptr && !onPhase(*h)) phase = false;
    }
    expect(ok && flagged == std::vector<std::uint64_t>({1, 11}), "two rewinds while one is pending: one restart, at hop 11");

    // A pending rewind that meets a join at the same boundary (b(25) = 2560): source 0, one flag.
    emg::Replay j = replay(7680, {2560}, 200);
    emg::Cursor jc = emg::openCursor(j);
    emg::advance(j, boundary(22, kRate) + 1, 1);
    emg::rewind(j);
    emg::advance(j, boundary(30, kRate), 2);
    ok = true;
    flagged.clear();
    for (std::uint64_t k = 1; k <= 30; ++k) {
        const emg::HopMeta* h = emg::nextHop(j, jc);
        if (h == nullptr || h->sourceIndex != h->firstSample - (k >= 26 ? 2560u : 0u)) ok = false;
        if (h != nullptr && (h->flags & emg::kSegmentStart) != 0) flagged.push_back(k);
        if (h != nullptr && !onPhase(*h)) phase = false;
    }
    expect(ok && flagged == std::vector<std::uint64_t>({1, 26}) && j.loops == 0,
           "rewind pending at a join: hop 26 at source 0 with one flag, not counted as a wrap");
    expect(phase, "rewinds: firstSample % 512 == sourceIndex % 512 for every hop of every case");
}

std::vector<unsigned char> fileBytes(std::uint16_t version, std::uint16_t channels, std::uint32_t rate, double scale,
                                     std::uint64_t frames, std::size_t payloadBytes, const char* magic = "SEMG") {
    std::vector<unsigned char> b(32 + payloadBytes, 0);
    const std::uint32_t reserved = 0;
    std::memcpy(&b[0], magic, 4);
    std::memcpy(&b[4], &version, 2);
    std::memcpy(&b[6], &channels, 2);
    std::memcpy(&b[8], &rate, 4);
    std::memcpy(&b[12], &reserved, 4);
    std::memcpy(&b[16], &scale, 8);
    std::memcpy(&b[24], &frames, 8);
    return b;
}

void refusals() {
    struct Case {
        const char* what;
        std::vector<unsigned char> bytes;
        bool accepted;
    };
    std::vector<unsigned char> truncatedHeader = fileBytes(1, 8, 2048, 5e-4, 0, 0);
    truncatedHeader.resize(31);
    const Case cases[] = {
        {"well-formed, 512 frames", fileBytes(1, 8, 2048, 5e-4, 512, 512 * 16), true},
        {"well-formed, no frames", fileBytes(1, 8, 2048, 5e-4, 0, 0), true},  // read_emg accepts it; init refuses it
        {"31 bytes", truncatedHeader, false},
        {"bad magic", fileBytes(1, 8, 2048, 5e-4, 512, 512 * 16, "SEMX"), false},
        {"version 2", fileBytes(2, 8, 2048, 5e-4, 512, 512 * 16), false},
        {"no channels", fileBytes(1, 0, 2048, 5e-4, 512, 512 * 16), false},
        {"rate 0", fileBytes(1, 8, 0, 5e-4, 512, 512 * 16), false},
        {"scale 0", fileBytes(1, 8, 2048, 0.0, 512, 512 * 16), false},
        {"negative scale", fileBytes(1, 8, 2048, -5e-4, 512, 512 * 16), false},
        {"scale not a number", fileBytes(1, 8, 2048, std::strtod("nan", nullptr), 512, 512 * 16), false},
        {"one byte short", fileBytes(1, 8, 2048, 5e-4, 512, 512 * 16 - 1), false},
        {"one byte long", fileBytes(1, 8, 2048, 5e-4, 512, 512 * 16 + 1), false},
        {"one frame long", fileBytes(1, 8, 2048, 5e-4, 512, 513 * 16), false},
        {"frame count that overflows", fileBytes(1, 8, 2048, 5e-4, 0x1000000000000020ull, 512), false},
    };
    for (const Case& c : cases) {
        emg::FileHeader h;
        const std::string err = emg::parseHeader(c.bytes.data(), c.bytes.size(), c.bytes.size(), h);
        expect(err.empty() == c.accepted, std::string("file: ") + c.what + (c.accepted ? " accepted" : " refused") +
                                              (err.empty() ? "" : " (" + err + ")"));
    }

    struct InitCase {
        const char* what;
        emg::FileHeader file;
        std::vector<std::uint64_t> joins;
        std::size_t ring;
        bool accepted;
    };
    const InitCase inits[] = {
        {"7680 samples, joins 2560 and 5120", header(7680), {2560, 5120}, 8, true},
        {"join at 0", header(7680), {0}, 8, true},
        {"empty file", header(0), {}, 8, false},
        {"length 7681", header(7681), {}, 8, false},
        {"length 1024 + 102 (a hop boundary, but not aligned)", header(1126), {}, 8, false},
        {"join at 2561", header(7680), {2561}, 8, false},
        {"join at 102 (a hop boundary, but not aligned)", header(7680), {102}, 8, false},
        {"join at the file length", header(7680), {7680}, 8, false},
        {"join past the end", header(7680), {10240}, 8, false},
        {"ring of 0 hops", header(7680), {}, 0, false},
        {"rate 10 Hz", header(7680, 10), {}, 8, false},
    };
    for (const InitCase& c : inits) {
        emg::Replay r;
        const std::string err = emg::init(r, c.file, c.joins, c.ring);
        expect(err.empty() == c.accepted, std::string("init: ") + c.what + (c.accepted ? " accepted" : " refused"));
    }

    struct JoinsCase {
        const char* what;
        const char* text;
        bool accepted;
        std::vector<std::uint64_t> want;
    };
    const JoinsCase texts[] = {
        {"two lines", "2560\n5120\n", true, {2560, 5120}},
        {"no final newline, comment, blank line, CRLF", "# joins\n\n2560\r\n5120", true, {2560, 5120}},
        {"empty", "", true, {}},
        {"a word", "2560\nfive\n", false, {}},
        {"a negative number", "-512\n", false, {}},
        {"two numbers on a line", "2560 5120\n", false, {}},
    };
    for (const JoinsCase& c : texts) {
        std::vector<std::uint64_t> got;
        const std::string err = emg::parseJoins(c.text, got);
        expect(err.empty() == c.accepted && (!c.accepted || got == c.want),
               std::string("joins file: ") + c.what + (c.accepted ? " accepted" : " refused"));
    }
}

int dump(const char* path, const char* hopsText) {
    emg::FileHeader h;
    std::vector<std::int16_t> samples;
    const std::string err = emg::loadFile(path, h, samples);
    if (!err.empty()) {
        fprintf(stderr, "emg_replay_test: %s\n", err.c_str());
        return 1;
    }
    printf("n_channels %u\nsample_rate_hz %u\nscale_mv %.17g\nn_samples %llu\n", h.nChannels, h.rate, h.scaleMv,
           static_cast<unsigned long long>(h.nSamples));
    printf("hop_ms %u\nhops_per_window %u\nfirst_sample %d\nlast_sample %d\nb", emg::kHopMs, emg::kHopsPerWindow,
           samples.empty() ? 0 : samples.front(), samples.empty() ? 0 : samples.back());
    const long hops = std::strtol(hopsText, nullptr, 10);
    for (long k = 0; k <= hops; ++k) printf(" %llu", static_cast<unsigned long long>(boundary(k, h.rate)));
    printf("\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "--dump") == 0) return dump(argv[2], argv[3]);
    schedule();
    hops();
    opening();
    overrun();
    sources();
    refusals();
    if (failures != 0) {
        printf("emg_replay_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("emg_replay_test: %d expectation(s) hold\n", checks);
    return 0;
}
