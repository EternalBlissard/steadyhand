// Host tests for the replay behind /dev/emg (emg-resmgr/replay.cpp): the hop schedule, where
// an open starts, what a slow reader loses, joins, wraps and rewinds, and which files and
// joins are refused; and sensor faults: which hops carry one, what their samples are, and
// when a fault is refused.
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
    expect(sizeof(emg::HopHeader) == 64 && emg::maxRecordBytes(kRate, 8) == 64 + 103 * 8 * 2,
           "record: header of 64 bytes, largest record at 8 channels");
}

// The same rule far out (docs/correspondence.md, "Arithmetic outside step()", item 1):
// b(k) = floor(k * rate * 50 / 1000) in 128-bit arithmetic, as ml/features.py computes it with
// unbounded integers, equals boundary() for every k up to the last one whose product
// k * rate * 50 still fits in 64 bits. At 2048 Hz that k is 180143985094819 (about 285000
// years of hops at 20 a second).
void scheduleFar() {
    const auto exact = [](std::uint64_t k, std::uint32_t rate) {
        return static_cast<std::uint64_t>(static_cast<unsigned __int128>(k) * rate * emg::kHopMs / 1000);
    };
    const std::uint64_t kMax = ~std::uint64_t{0} / (static_cast<std::uint64_t>(kRate) * emg::kHopMs);
    expect(kMax == 180143985094819ull, "far schedule: last k before the product leaves 64 bits is " + n(kMax));
    const std::uint64_t starts[] = {1ull << 32, 1ull << 40, 1ull << 47, kMax - 1000};
    bool same = true, sizes = true, cycle = true;
    for (std::uint64_t start : starts) {
        for (std::uint64_t k = start; k <= start + 1000; ++k) {
            if (boundary(k, kRate) != exact(k, kRate)) same = false;
            const std::uint64_t len = boundary(k, kRate) - boundary(k - 1, kRate);
            if (len != 102 && len != 103) sizes = false;
            if (k + 5 <= kMax && boundary(k + 5, kRate) != boundary(k, kRate) + 512) cycle = false;
        }
    }
    expect(same, "far schedule: boundary() equals the unbounded rule near 2^32, 2^40, 2^47 and the last k");
    expect(sizes, "far schedule: every hop there has 102 or 103 samples");
    expect(cycle, "far schedule: b(k + 5) = b(k) + 512 there");
    expect(boundary(kMax + 1, kRate) != exact(kMax + 1, kRate),
           "far schedule: one hop beyond the last k the 64-bit product wraps (the written limit)");
    // The largest rate a file header can name: hops still fit in nSamples (uint32).
    const std::uint32_t top = ~std::uint32_t{0};
    expect(emg::maxHopSamples(top) == 214748365u && boundary(1, top) == exact(1, top),
           "far schedule: at rate 2^32 - 1 a hop has at most 214748365 samples, within uint32");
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
    const emg::HopHeader h = emg::makeHeader(r, m, c.overruns, 0);
    expect(h.magic == emg::kHopMagic && h.hop == 5 && h.firstSample == 409 && h.sourceIndex == 409 &&
               h.nSamples == 103 && h.nChannels == 8 && h.overruns == 3 && h.completedNs == 4000 && h.reserved == 0 &&
               h.pad == 0 && h.receiptId == 0,
           "header: carries the hop and the cursor's overrun count; no receipt id unless one is given");
    const emg::HopHeader cited = emg::makeHeader(r, m, 0, 0x123456789abcull);
    expect(cited.receiptId == 0x123456789abcull && cited.overruns == 0 && cited.hop == 5 && cited.completedNs == 4000,
           "header: carries the receipt id it is given, nothing else changes");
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

// ---- Which hops complete a window for an open (completesWindow) ----------------------------

// What one open was handed, in order, and what the cursor said about each hop.
struct Handed {
    std::uint64_t hop;
    std::uint32_t flags;
    std::uint32_t overruns;  // the cursor's count when the hop went out
    bool completes;
};

void hand(emg::Replay& r, emg::Cursor& c, std::vector<Handed>& out) {
    while (const emg::HopMeta* m = emg::nextHop(r, c)) out.push_back({m->hop, m->flags, c.overruns, emg::completesWindow(c)});
}

// The rule written out on the list itself: the hop and the three handed out before it are
// consecutive numbers, no overrun was counted between them, none of the last three starts a
// segment.
bool completesByList(const std::vector<Handed>& h, std::size_t i) {
    if (i < 3) return false;
    for (std::size_t j = i - 2; j <= i; ++j) {
        if (h[j].hop != h[j - 1].hop + 1 || h[j].overruns != h[j - 1].overruns) return false;
        if ((h[j].flags & emg::kSegmentStart) != 0) return false;
    }
    return true;
}

std::string completing(const std::vector<Handed>& h) {
    std::string s;
    for (const Handed& x : h)
        if (x.completes) s += (s.empty() ? "" : " ") + n(x.hop);
    return s;
}

bool agrees(const std::vector<Handed>& h) {
    for (std::size_t i = 0; i < h.size(); ++i)
        if (h[i].completes != completesByList(h, i)) return false;
    return true;
}

void windowHops() {
    {   // warmup, then one window per hop
        emg::Replay r = replay(7680);
        emg::Cursor c = emg::openCursor(r);
        expect(!emg::completesWindow(c), "window: a new open completes nothing");
        std::vector<Handed> got;
        for (std::uint64_t k = 1; k <= 9; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, c, got);
        }
        expect(completing(got) == "4 5 6 7 8 9" && agrees(got),
               "window: the first three hops of an open complete none, then every hop does (" + completing(got) + ")");
        expect(emg::nextHop(r, c) == nullptr && emg::completesWindow(c) && c.contiguous == emg::kHopsPerWindow,
               "window: a read that finds no hop changes nothing, the count stops at four");
    }
    {   // an open mid-stream warms up on its own hops; a second open has its own count
        emg::Replay r = replay(7680);
        emg::Cursor first = emg::openCursor(r);
        std::vector<Handed> a, b;
        for (std::uint64_t k = 1; k <= 6; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, first, a);
        }
        emg::Cursor second = emg::openCursor(r);   // on the boundary after hop 6: due hop 7
        for (std::uint64_t k = 7; k <= 12; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, first, a);
            hand(r, second, b);
        }
        expect(completing(a) == "4 5 6 7 8 9 10 11 12" && completing(b) == "10 11 12" && agrees(a) && agrees(b),
               "window: two opens count separately; one opened before hop 7 completes its first window at hop 10 (" +
                   completing(b) + ")");
    }
    {   // join at 2560 = b(25): hop 26 starts a segment
        emg::Replay r = replay(7680, {2560});
        emg::Cursor c = emg::openCursor(r);
        std::vector<Handed> got;
        for (std::uint64_t k = 1; k <= 31; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, c, got);
        }
        bool ok = agrees(got);
        for (const Handed& x : got)
            if (x.completes != (x.hop >= 4 && (x.hop <= 25 || x.hop >= 29))) ok = false;
        expect(ok, "window: no window holds hops from both sides of a segment start: 26, 27 and 28 complete none, 29 does");
    }
    {   // wrap: 2560 samples are 25 hops, hop 26 starts the file again
        emg::Replay r = replay(2560);
        emg::Cursor c = emg::openCursor(r);
        std::vector<Handed> got;
        for (std::uint64_t k = 1; k <= 30; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, c, got);
        }
        expect(agrees(got) && completing(got).find("25 29 30") != std::string::npos && r.loops == 1,
               "window: a wrap of the file is a segment start like a join");
    }
    {   // rewind asked inside hop 8: takes effect at b(10), hop 11 starts a segment
        emg::Replay r = replay(7680);
        emg::Cursor c = emg::openCursor(r);
        std::vector<Handed> got;
        for (std::uint64_t k = 1; k <= 15; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, c, got);
            if (k == 7) {
                emg::advance(r, boundary(7, kRate) + 10, 7);
                emg::rewind(r);
            }
        }
        expect(agrees(got) && completing(got) == "4 5 6 7 8 9 10 14 15",
               "window: after a rewind the first three hops complete none (" + completing(got) + ")");
    }
    {   // overrun: ring of 8, the reader stops after hop 6 and comes back 20 hops later
        emg::Replay r = replay(7680, {}, 8);
        emg::Cursor c = emg::openCursor(r);
        std::vector<Handed> got;
        for (std::uint64_t k = 1; k <= 6; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, c, got);
        }
        emg::advance(r, boundary(24, kRate), 24);   // held: 17..24; due: 7
        hand(r, c, got);
        expect(c.overruns == 10 && agrees(got) && completing(got) == "4 5 6 20 21 22 23 24",
               "window: after an overrun skip the hops before it count for nothing: 17, 18 and 19 complete none (" +
                   completing(got) + ")");
        // A backlog without a skip is still four consecutive hops: each completes a window.
        emg::Replay s = replay(7680, {}, 8);
        emg::Cursor d = emg::openCursor(s);
        std::vector<Handed> late;
        emg::advance(s, boundary(8, kRate), 8);
        hand(s, d, late);
        expect(d.overruns == 0 && agrees(late) && completing(late) == "4 5 6 7 8",
               "window: a backlog inside the ring loses nothing and completes a window per hop from the fourth");
    }
    {   // a segment start right after an overrun skip, and a skip that lands on a segment start
        emg::Replay r = replay(7680, {2560}, 8);
        emg::Cursor c = emg::openCursor(r);
        std::vector<Handed> got;
        for (std::uint64_t k = 1; k <= 5; ++k) {
            emg::advance(r, boundary(k, kRate), k);
            hand(r, c, got);
        }
        emg::advance(r, boundary(32, kRate), 32);   // held: 25..32, hop 26 starts a segment
        hand(r, c, got);
        expect(agrees(got) && completing(got) == "4 5 29 30 31 32",
               "window: skip to hop 25, segment start at 26: the first window after both ends at hop 29 (" + completing(got) + ")");
    }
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

// ---- sensor faults -------------------------------------------------------------------

// A file whose samples are small (noise never saturates) and differ by frame and channel.
std::vector<std::int16_t> smallFile(std::uint64_t frames, std::int16_t offset = -1000) {
    std::vector<std::int16_t> v(frames * 8);
    for (std::uint64_t i = 0; i < frames; ++i)
        for (std::uint64_t ch = 0; ch < 8; ++ch) v[i * 8 + ch] = static_cast<std::int16_t>((i * 8 + ch) % 2001 + offset);
    return v;
}

struct Got {
    emg::HopMeta m;
    bool faulted = false;
    std::vector<std::int16_t> data;  // what a reader gets
};

// Everything the cursor is due, as a reader would get it.
void take(emg::Replay& r, emg::Cursor& c, const std::vector<std::int16_t>& file, std::vector<Got>& out) {
    while (const emg::HopMeta* m = emg::nextHop(r, c)) {
        Got g;
        g.m = *m;
        g.data.assign(static_cast<std::size_t>(m->nSamples) * 8, 12345);
        g.faulted = emg::applyFault(r, *m, file.data(), g.data.data());
        if (!g.faulted) g.data.assign(file.begin() + static_cast<std::ptrdiff_t>(m->sourceIndex * 8),
                                      file.begin() + static_cast<std::ptrdiff_t>((m->sourceIndex + m->nSamples) * 8));
        out.push_back(g);
    }
}

// Hops 1..upTo one at a time, read by one cursor opened at sample 0. `atHop5` runs once hop 5
// is complete, `atHop12` 50 samples into hop 13.
template <typename A, typename B>
std::vector<Got> run(emg::Replay& r, const std::vector<std::int16_t>& file, std::uint64_t upTo, A atHop5, B atHop12) {
    std::vector<Got> got;
    emg::Cursor c = emg::openCursor(r);
    for (std::uint64_t k = 1; k <= upTo; ++k) {
        emg::advance(r, boundary(k, kRate), k * 1000);
        take(r, c, file, got);
        if (k == 5) atHop5();
        if (k == 12) {
            emg::advance(r, boundary(12, kRate) + 50, 12500);
            atHop12();
        }
    }
    return got;
}

void nothing() {}

bool sameAsFile(const Got& g, const std::vector<std::int16_t>& file) {
    for (std::size_t i = 0; i < g.data.size(); ++i)
        if (g.data[i] != file[g.m.sourceIndex * 8 + i]) return false;
    return true;
}

// Every frame of the hop is the file's frame `frame`.
bool flatAt(const Got& g, const std::vector<std::int16_t>& file, std::uint64_t frame) {
    for (std::size_t i = 0; i < g.data.size(); ++i)
        if (g.data[i] != file[frame * 8 + i % 8]) return false;
    return true;
}

// Every sample is the file's plus noiseAt() of its global index and channel (no saturation in
// these files). `nonZero` counts the samples that differ from the file.
bool noiseRule(const Got& g, const std::vector<std::int16_t>& file, long& nonZero) {
    for (std::size_t i = 0; i < g.data.size(); ++i) {
        const std::int32_t d = g.data[i] - file[g.m.sourceIndex * 8 + i];
        if (d < -200 || d > 200 || d != emg::noiseAt(g.m.firstSample + i / 8, static_cast<std::uint32_t>(i % 8))) return false;
        if (d != 0) ++nonZero;
    }
    return true;
}

void faults() {
    const std::vector<std::int16_t> file = smallFile(7680);
    emg::FaultReply reply{};

    {   // Flatline over hops 6..45 of a file with joins.
        emg::Replay r = replay(7680, {2560, 5120});
        emg::FaultResult set = emg::FaultResult::Invalid;
        const std::vector<Got> got = run(r, file, 60, [&] { set = emg::setFault(r, emg::kFaultFlatline, 40, reply); }, nothing);
        expect(set == emg::FaultResult::Set && reply.firstHop == 6 && reply.lastHop == 45,
               "flatline set after hop 5 for 40 hops: hops 6 to 45");
        bool range = got.size() == 60, outside = true, flat = true, headers = true;
        for (const Got& g : got) {
            const bool in = g.m.hop >= 6 && g.m.hop <= 45;
            if (g.faulted != in || (emg::faultOf(r, g.m.hop) != 0) != in) range = false;
            if (!in && !sameAsFile(g, file)) outside = false;
            if (in && !flatAt(g, file, 512)) flat = false;
            // The file is 75 hops: no wrap in 60, so the source position is the global one.
            if (g.m.sourceIndex != g.m.firstSample || g.m.nSamples != boundary(g.m.hop, kRate) - g.m.firstSample ||
                (g.m.flags != 0) != (g.m.hop == 1 || g.m.hop == 26 || g.m.hop == 51))
                headers = false;
        }
        expect(range, "flatline: exactly hops 6 to 45 carry the fault");
        expect(outside, "flatline: hops 1 to 5 and 46 to 60 are the file's samples");
        expect(flat, "flatline: every frame of hops 6 to 45 is the file's frame 512, the first frame of hop 6");
        bool own = true;
        for (std::size_t ch = 1; ch < 8; ++ch)
            if (file[512 * 8 + ch] == file[512 * 8]) own = false;
        expect(own, "flatline: each channel is held at its own value");
        expect(headers, "flatline: hop numbers, lengths, source positions and the flags at the joins are as without a fault");
    }

    std::vector<Got> plain;
    {   // Noise over hops 6..45.
        emg::Replay r = replay(7680, {2560, 5120});
        emg::FaultResult set = emg::FaultResult::Invalid;
        plain = run(r, file, 60, [&] { set = emg::setFault(r, emg::kFaultNoise, 40, reply); }, nothing);
        expect(set == emg::FaultResult::Set && reply.firstHop == 6 && reply.lastHop == 45, "noise set after hop 5: hops 6 to 45");
        bool range = plain.size() == 60, outside = true, rule = true;
        long nonZero = 0, samples = 0;
        for (const Got& g : plain) {
            const bool in = g.m.hop >= 6 && g.m.hop <= 45;
            if (g.faulted != in) range = false;
            if (!in && !sameAsFile(g, file)) outside = false;
            if (in && !noiseRule(g, file, nonZero)) rule = false;
            if (in) samples += static_cast<long>(g.data.size());
        }
        expect(range && outside, "noise: exactly hops 6 to 45 carry the fault, the others are the file's samples");
        expect(rule, "noise: every sample is within 200 counts of the file and is the file plus noiseAt(global sample, channel)");
        expect(samples == 4096 * 8 && nonZero > samples * 9 / 10, "noise: not all zero (" + n(static_cast<std::uint64_t>(nonZero)) +
                                                                      " of " + n(static_cast<std::uint64_t>(samples)) + " samples differ)");
        // A second call and a second cursor: hops 38..45 are still in the ring after hop 45.
        emg::Replay again = replay(7680, {2560, 5120});
        emg::Cursor a = emg::openCursor(again);
        std::vector<Got> first, second, other;
        for (std::uint64_t k = 1; k <= 45; ++k) {
            emg::advance(again, boundary(k, kRate), k * 1000);
            if (k == 5) emg::setFault(again, emg::kFaultNoise, 40, reply);
            if (k < 38) take(again, a, file, first);
        }
        emg::Cursor b = a;
        take(again, a, file, second);
        take(again, b, file, other);
        bool same = second.size() == 8 && other.size() == 8;
        for (std::size_t i = 0; same && i < 8; ++i)
            same = second[i].data == other[i].data && second[i].data == plain[37 + i].data && second[i].faulted;
        expect(same, "noise: a second cursor and a second run get the same samples for the same hops");
    }
    {   // The spread of noiseAt, and saturation.
        long low = 0, high = 0, zero = 0;
        std::int32_t least = 0, most = 0;
        std::uint64_t up = 0, down = 0;
        bool haveUp = false, haveDown = false;
        for (std::uint64_t s = 0; s < 20000; ++s) {
            for (std::uint32_t ch = 0; ch < 8; ++ch) {
                const std::int32_t v = emg::noiseAt(s, ch);
                least = v < least ? v : least;
                most = v > most ? v : most;
                if (v < 0) ++low;
                else if (v > 0) ++high;
                else ++zero;
                if (ch == 0 && v > 0 && !haveUp) up = s, haveUp = true;
                if (ch == 0 && v < 0 && !haveDown) down = s, haveDown = true;
            }
        }
        expect(least == -200 && most == 200 && low > 78000 && high > 78000 && zero < 1000,
               "noiseAt: reaches -200 and +200, never beyond, about as often below 0 as above");
        expect(emg::noiseAt(7, 0) != emg::noiseAt(7, 1) || emg::noiseAt(8, 0) != emg::noiseAt(8, 1),
               "noiseAt: channels of one sample do not share a value");
        expect(haveUp && haveDown && emg::noisy(32767, up, 0) == 32767 && emg::noisy(-32768, down, 0) == -32768 &&
                   emg::noisy(32700, up, 0) > 32700 && emg::noisy(-32700, down, 0) < -32700,
               "noise saturates at both ends of int16 and does not wrap");
        static_assert(emg::noiseAt(0, 0) >= -200 && emg::noiseAt(0, 0) <= 200, "noiseAt is a constant expression");
    }
    {   // A rewind inside the fault (asked 50 samples into hop 13: source 0 from hop 16).
        for (const std::uint32_t mode : {emg::kFaultNoise, emg::kFaultFlatline}) {
            emg::Replay r = replay(7680, {2560, 5120});
            const std::vector<Got> got = run(r, file, 60, [&] { emg::setFault(r, mode, 40, reply); }, [&] { emg::rewind(r); });
            bool range = got.size() == 60, rewound = false, rule = true;
            long nonZero = 0;
            for (const Got& g : got) {
                const bool in = g.m.hop >= 6 && g.m.hop <= 45;
                if (g.faulted != in) range = false;
                if (g.m.hop == 16 && g.m.sourceIndex == 0 && g.m.flags == emg::kSegmentStart) rewound = true;
                if (!in) rule = rule && sameAsFile(g, file);
                else if (mode == emg::kFaultFlatline) rule = rule && flatAt(g, file, 512);
                else rule = rule && noiseRule(g, file, nonZero);
            }
            const std::string name = emg::faultName(mode);
            expect(rewound && range && r.fault.firstHop == 6 && r.fault.lastHop == 45,
                   name + ": a rewind inside the fault moves the source to 0 at hop 16 and leaves the fault on hops 6 to 45");
            if (mode == emg::kFaultFlatline) {
                expect(rule, "flatline: after the rewind the frames are still frame 512, the first frame of hop 6");
            } else {
                // Same global sample, same noise: the difference to the file is that of the run without a rewind.
                bool sameNoise = rule;
                for (std::size_t i = 0; sameNoise && i < 60; ++i)
                    for (std::size_t j = 0; j < got[i].data.size(); ++j)
                        if (got[i].data[j] - file[got[i].m.sourceIndex * 8 + j] != plain[i].data[j] - file[plain[i].m.sourceIndex * 8 + j])
                            sameNoise = false;
                expect(sameNoise, "noise: a rewind changes the file sample under a global sample, not its noise");
            }
        }
    }
    {   // A rewind that takes effect before the fault's first hop: the flat frame is that hop's.
        emg::Replay r = replay(7680);
        const std::vector<Got> got = run(r, file, 12, [&] {
            emg::setFault(r, emg::kFaultFlatline, 4, reply);
            emg::rewind(r);   // on b(5) = 512: at once
        }, nothing);
        expect(got.size() == 12 && got[5].m.sourceIndex == 0 && flatAt(got[5], file, 0) && flatAt(got[8], file, 0) &&
                   got[8].faulted && !got[9].faulted,
               "flatline: the frame held is the first frame of the fault's first hop as that hop came out (source 0 after a rewind)");
    }
    {   // A wrap inside the fault: a file of 25 hops.
        const std::vector<std::int16_t> shortFile = smallFile(2560);
        for (const std::uint32_t mode : {emg::kFaultNoise, emg::kFaultFlatline}) {
            emg::Replay r = replay(2560);
            const std::vector<Got> got = run(r, shortFile, 60, [&] { emg::setFault(r, mode, 40, reply); }, nothing);
            bool ok = got.size() == 60 && r.loops == 2 && got[25].m.sourceIndex == 0;
            long nonZero = 0;
            for (const Got& g : got) {
                const bool in = g.m.hop >= 6 && g.m.hop <= 45;
                if (g.faulted != in) ok = false;
                else if (!in) ok = ok && sameAsFile(g, shortFile);
                else if (mode == emg::kFaultFlatline) ok = ok && flatAt(g, shortFile, 512);
                else ok = ok && noiseRule(g, shortFile, nonZero);
            }
            expect(ok, std::string(emg::faultName(mode)) + ": a wrap inside the fault changes neither the hop range nor the rule");
        }
    }
    {   // Refusals, and the second fault.
        emg::Replay r = replay(7680);
        emg::advance(r, boundary(5, kRate), 5000);
        reply = emg::FaultReply{111, 222};
        bool invalid = true;
        for (const std::uint32_t mode : {0u, 3u, 0xffffffffu})
            if (emg::setFault(r, mode, 40, reply) != emg::FaultResult::Invalid) invalid = false;
        for (const std::uint32_t hops : {0u, 201u, 0xffffffffu})
            if (emg::setFault(r, emg::kFaultNoise, hops, reply) != emg::FaultResult::Invalid) invalid = false;
        expect(invalid && r.fault.mode == 0 && reply.firstHop == 111 && reply.lastHop == 222 && emg::faultOf(r, 6) == 0,
               "fault refused as invalid: mode 0, 3; 0 hops, 201 hops; nothing changes");
        expect(emg::setFault(r, emg::kFaultFlatline, 200, reply) == emg::FaultResult::Set && reply.firstHop == 6 && reply.lastHop == 205,
               "fault of 200 hops accepted");

        emg::Replay b = replay(7680);
        emg::advance(b, boundary(5, kRate), 5000);
        emg::setFault(b, emg::kFaultFlatline, 40, reply);
        emg::Cursor lagging = emg::openCursor(b);   // next hop 6
        expect(emg::setFault(b, emg::kFaultNoise, 40, reply) == emg::FaultResult::Busy && b.fault.mode == emg::kFaultFlatline &&
                   reply.firstHop == 6,
               "a second fault at once: busy, the first stays");
        emg::advance(b, boundary(45, kRate), 45000);
        expect(emg::setFault(b, emg::kFaultNoise, 40, reply) == emg::FaultResult::Busy, "busy when the first fault's last hop is just complete");
        emg::advance(b, boundary(52, kRate), 52000);
        expect(emg::setFault(b, emg::kFaultNoise, 40, reply) == emg::FaultResult::Busy,
               "busy 7 hops later: hop 45 is still in the ring of 8");
        std::vector<Got> late;
        take(b, lagging, file, late);   // overrun to the oldest held: 45
        expect(!late.empty() && late.front().m.hop == 45 && late.front().faulted && flatAt(late.front(), file, 512) && !late[1].faulted,
               "a reader lagging inside the ring still gets hop 45 flat");
        emg::advance(b, boundary(53, kRate), 53000);
        expect(emg::setFault(b, emg::kFaultNoise, 40, reply) == emg::FaultResult::Set && reply.firstHop == 54 && reply.lastHop == 93 &&
                   emg::faultOf(b, 45) == 0 && emg::faultOf(b, 54) == emg::kFaultNoise,
               "8 hops later hop 45 is out of the ring: the second fault is set, hops 54 to 93");
        std::vector<Got> rest;
        emg::advance(b, boundary(54, kRate), 54000);
        take(b, lagging, file, rest);
        long nonZero = 0;
        expect(rest.size() == 2 && rest[0].m.hop == 53 && !rest[0].faulted && rest[1].m.hop == 54 && rest[1].faulted &&
                   noiseRule(rest[1], file, nonZero) && nonZero > 0 && lagging.overruns == 39,
               "hop 53 is the file's, hop 54 is noise");
        emg::Replay fresh;
        const std::string err = emg::init(fresh, header(7680), {}, 8);
        expect(err.empty() && fresh.fault.mode == 0, "init: no fault");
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
    scheduleFar();
    hops();
    opening();
    overrun();
    windowHops();
    sources();
    refusals();
    faults();
    if (failures != 0) {
        printf("emg_replay_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("emg_replay_test: %d expectation(s) hold\n", checks);
    return 0;
}
