// Host tests for the classifier's window (classifier/window.cpp): when a window exists, what
// a gap and a segment start do to it, what it holds, which windows are exactly flat, the
// Q15 confidence, and the gesture sent for a model class (classifier/hold.h).
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdio>
#include <string>
#include <vector>

#include "../classifier/hold.h"
#include "../classifier/window.h"
#include "../common/emg_stream.h"

using namespace steadyhand;
using classifier::Assembler;
using classifier::Push;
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
const std::uint32_t kChannels = 8;

// The count of channel `ch` at global sample `i`: different for every sample and channel.
std::int16_t value(std::uint64_t i, std::uint32_t ch) { return static_cast<std::int16_t>((i * 8 + ch) & 0x7fff); }

emg::HopHeader header(std::uint64_t hop, std::uint32_t flags = 0, std::uint32_t overruns = 0) {
    emg::HopHeader h{};
    h.magic = emg::kHopMagic;
    h.flags = flags;
    h.hop = hop;
    h.firstSample = boundary(hop - 1, kRate);
    h.sourceIndex = h.firstSample;
    h.nSamples = static_cast<std::uint32_t>(boundary(hop, kRate) - boundary(hop - 1, kRate));
    h.nChannels = kChannels;
    h.overruns = overruns;
    return h;
}

Push push(Assembler& a, std::uint64_t hop, std::uint32_t flags = 0, std::uint32_t overruns = 0) {
    const emg::HopHeader h = header(hop, flags, overruns);
    std::vector<std::int16_t> data(static_cast<std::size_t>(h.nSamples) * kChannels);
    for (std::uint32_t i = 0; i < h.nSamples; ++i)
        for (std::uint32_t ch = 0; ch < kChannels; ++ch) data[i * kChannels + ch] = value(h.firstSample + i, ch);
    return a.push(h, data.data());
}

// The window is hops first..first+3 of the schedule, sample for sample.
bool holds(const Assembler& a, std::uint64_t first) {
    const std::uint64_t from = boundary(first - 1, kRate), to = boundary(first + 3, kRate);
    if (a.hops() != 4 || a.first().hop != first || a.last().hop != first + 3 || a.nSamples() != to - from) return false;
    for (std::uint64_t i = from; i < to; ++i)
        for (std::uint32_t ch = 0; ch < kChannels; ++ch)
            if (a.samples()[(i - from) * kChannels + ch] != value(i, ch)) return false;
    return true;
}

const char* name(Push p) {
    switch (p) {
        case Push::None: return "None";
        case Push::Window: return "Window";
        case Push::Gap: return "Gap";
        case Push::Segment: return "Segment";
    }
    return "?";
}

struct Step {
    std::uint64_t hop;
    std::uint32_t flags;
    std::uint32_t overruns;
    Push want;
    std::uint64_t windowFirst;  // first hop of the window when want == Window
};

void sequence(const char* what, const std::vector<Step>& steps) {
    Assembler a(kChannels, emg::maxHopSamples(kRate));
    for (const Step& s : steps) {
        const Push got = push(a, s.hop, s.flags, s.overruns);
        expect(got == s.want, std::string(what) + ": hop " + n(s.hop) + " gives " + name(s.want) + " (got " + name(got) + ")");
        if (got == Push::Window && s.want == Push::Window)
            expect(holds(a, s.windowFirst),
                   std::string(what) + ": the window at hop " + n(s.hop) + " is hops " + n(s.windowFirst) + ".." +
                       n(s.windowFirst + 3) + ", sample for sample");
        if (got == Push::Gap) expect(a.hops() == 0, std::string(what) + ": nothing is held after the gap at hop " + n(s.hop));
    }
}

void windows() {
    const std::uint32_t S = emg::kSegmentStart;
    sequence("warmup", {{1, S, 0, Push::None, 0},
                        {2, 0, 0, Push::None, 0},
                        {3, 0, 0, Push::None, 0},
                        {4, 0, 0, Push::Window, 1},
                        {5, 0, 0, Push::Window, 2},
                        {6, 0, 0, Push::Window, 3}});
    sequence("open in the middle of the stream", {{41, 0, 0, Push::None, 0},
                                                  {42, 0, 0, Push::None, 0},
                                                  {43, 0, 0, Push::None, 0},
                                                  {44, 0, 0, Push::Window, 41}});
    sequence("missing hop number", {{7, 0, 0, Push::None, 0},
                                    {8, 0, 0, Push::None, 0},
                                    {9, 0, 0, Push::None, 0},
                                    {10, 0, 0, Push::Window, 7},
                                    {12, 0, 0, Push::Gap, 0},
                                    // after the reopen
                                    {14, 0, 0, Push::None, 0},
                                    {15, 0, 0, Push::None, 0},
                                    {16, 0, 0, Push::None, 0},
                                    {17, 0, 0, Push::Window, 14}});
    sequence("overruns rise", {{7, 0, 0, Push::None, 0},
                               {8, 0, 0, Push::None, 0},
                               {9, 0, 0, Push::None, 0},
                               {10, 0, 0, Push::Window, 7},
                               {23, 0, 12, Push::Gap, 0},
                               {25, 0, 0, Push::None, 0},
                               {26, 0, 0, Push::None, 0},
                               {27, 0, 0, Push::None, 0},
                               {28, 0, 0, Push::Window, 25}});
    sequence("overruns rise although the hop number follows", {{7, 0, 0, Push::None, 0}, {8, 0, 1, Push::Gap, 0}});
    sequence("first hop after an open already reports a loss", {{30, 0, 3, Push::Gap, 0}});
    sequence("gap during warmup", {{7, 0, 0, Push::None, 0},
                                   {8, 0, 0, Push::None, 0},
                                   {10, 0, 0, Push::Gap, 0},
                                   {11, 0, 0, Push::None, 0},
                                   {12, 0, 0, Push::None, 0},
                                   {13, 0, 0, Push::None, 0},
                                   {14, 0, 0, Push::Window, 11}});
    sequence("segment start as hop 3 of a window", {{21, 0, 0, Push::None, 0},
                                                    {22, 0, 0, Push::None, 0},
                                                    {23, S, 0, Push::Segment, 0},
                                                    {24, 0, 0, Push::None, 0},
                                                    {25, 0, 0, Push::None, 0},
                                                    {26, 0, 0, Push::Window, 23},
                                                    {27, 0, 0, Push::Window, 24}});
    sequence("segment start after a full window", {{21, 0, 0, Push::None, 0},
                                                   {22, 0, 0, Push::None, 0},
                                                   {23, 0, 0, Push::None, 0},
                                                   {24, 0, 0, Push::Window, 21},
                                                   {25, 0, 0, Push::Window, 22},
                                                   {26, S, 0, Push::Segment, 0},
                                                   {27, 0, 0, Push::None, 0},
                                                   {28, 0, 0, Push::None, 0},
                                                   {29, 0, 0, Push::Window, 26}});
    sequence("two segment starts three hops apart", {{21, 0, 0, Push::None, 0},
                                                     {22, S, 0, Push::Segment, 0},
                                                     {23, 0, 0, Push::None, 0},
                                                     {24, 0, 0, Push::None, 0},
                                                     {25, S, 0, Push::Segment, 0},
                                                     {26, 0, 0, Push::None, 0},
                                                     {27, 0, 0, Push::None, 0},
                                                     {28, 0, 0, Push::Window, 25}});
    sequence("segment start as the first hop after an open drops nothing", {{26, S, 0, Push::None, 0},
                                                                           {27, 0, 0, Push::None, 0},
                                                                           {28, 0, 0, Push::None, 0},
                                                                           {29, 0, 0, Push::Window, 26}});

    // Window lengths over a long run: 409 or 410 samples, both seen, each b(k) - b(k-4).
    Assembler a(kChannels, emg::maxHopSamples(kRate));
    bool lengths = true, contents = true;
    int short409 = 0, long410 = 0;
    for (std::uint64_t k = 1; k <= 200; ++k) {
        if (push(a, k) != Push::Window) continue;
        const std::size_t len = a.nSamples();
        if (len != boundary(k, kRate) - boundary(k - 4, kRate) || (len != 409 && len != 410)) lengths = false;
        if (len == 409) ++short409;
        if (len == 410) ++long410;
        if (!holds(a, k - 3)) contents = false;
    }
    expect(lengths && short409 > 0 && long410 > 0,
           "lengths: every window of hops 1..200 has 409 or 410 samples (" + n(short409) + " and " + n(long410) + ")");
    expect(contents, "contents: every window of hops 1..200 equals its four hops laid end to end");

    // reset() is the state after a new open: no hop held, the overrun count starts again.
    Assembler b(kChannels, emg::maxHopSamples(kRate));
    push(b, 5, 0, 0);
    push(b, 6, 0, 0);
    b.reset();
    expect(b.hops() == 0 && push(b, 40) == Push::None && push(b, 41) == Push::None && push(b, 42) == Push::None &&
               push(b, 43) == Push::Window && holds(b, 40),
           "reset: a later hop number is no gap, and four new hops are needed");
}

std::vector<std::int16_t> constant(std::size_t frames, const std::vector<std::int16_t>& perChannel) {
    std::vector<std::int16_t> v(frames * kChannels);
    for (std::size_t i = 0; i < frames; ++i)
        for (std::uint32_t ch = 0; ch < kChannels; ++ch) v[i * kChannels + ch] = perChannel[ch];
    return v;
}

// The receipt id travels in the hop header: the window's id is the one in its newest hop.
void receiptIds() {
    Assembler a(kChannels, emg::maxHopSamples(kRate));
    const auto feed = [&](std::uint64_t hop, std::uint64_t id, std::uint32_t flags = 0) {
        emg::HopHeader h = header(hop, flags);
        h.receiptId = id;
        const std::vector<std::int16_t> data(static_cast<std::size_t>(h.nSamples) * kChannels, 1);
        return a.push(h, data.data());
    };
    bool ok = feed(1, 0) == Push::None && feed(2, 0) == Push::None && feed(3, 0) == Push::None;
    ok = ok && feed(4, 71) == Push::Window && a.last().hop == 4 && a.last().receiptId == 71 && a.first().receiptId == 0;
    ok = ok && feed(5, 72) == Push::Window && a.last().receiptId == 72;
    ok = ok && feed(6, 0) == Push::Window && a.last().receiptId == 0;
    expect(ok, "receipt id: a window's id is the one its newest hop carries, 0 when that hop carries none");
    // After a segment start the three hops that complete no window carry no id from the source;
    // an id on an older hop of the window is never the window's.
    ok = feed(7, 0, emg::kSegmentStart) == Push::Segment && feed(8, 0) == Push::None && feed(9, 0) == Push::None &&
         feed(10, 73) == Push::Window && a.last().receiptId == 73 && a.first().hop == 7;
    expect(ok, "receipt id: the first window after a segment start cites the id of its own newest hop");
}

void flat() {
    using classifier::isFlat;
    const std::vector<std::int16_t> zeros(kChannels, 0);
    const std::vector<std::int16_t> levels = {120, -340, 7, 32767, -32768, 1, -1, 2048};
    const std::size_t frames = 410;

    std::vector<std::int16_t> w = constant(frames, zeros);
    expect(isFlat(w.data(), frames, kChannels), "flat: all zero");
    w = constant(frames, levels);
    expect(isFlat(w.data(), frames, kChannels), "flat: each channel its own constant");
    expect(isFlat(w.data(), 409, kChannels), "flat: the same at 409 samples");

    // One sample of one channel off by 1, at the start, in the middle and at the end, for
    // the first and the last channel.
    bool noneFlat = true;
    for (std::size_t at : {std::size_t{0}, frames / 2, frames - 1}) {
        for (std::uint32_t ch : {0u, kChannels - 1}) {
            std::vector<std::int16_t> one = constant(frames, levels);
            one[at * kChannels + ch] = static_cast<std::int16_t>(one[at * kChannels + ch] + (ch == 0 ? 1 : -1));
            if (isFlat(one.data(), frames, kChannels)) noneFlat = false;
        }
    }
    expect(noneFlat, "flat: one sample of one channel off by 1 is not flat (6 places)");

    // Low-amplitude input that varies: every channel moves between -1, 0 and 1.
    std::vector<std::int16_t> noise(frames * kChannels);
    std::uint32_t state = 12345;
    for (std::int16_t& x : noise) {
        state = state * 1664525u + 1013904223u;
        x = static_cast<std::int16_t>(static_cast<int>((state >> 16) % 3) - 1);
    }
    expect(!isFlat(noise.data(), frames, kChannels), "flat: varied noise of one count is not flat");

    // Seven channels flat and one varying: not flat (a partial failure is not detected).
    std::vector<std::int16_t> partial = constant(frames, zeros);
    for (std::size_t i = 0; i < frames; ++i) partial[i * kChannels + 3] = static_cast<std::int16_t>(i % 5);
    expect(!isFlat(partial.data(), frames, kChannels), "flat: seven flat channels and one varying is not flat");

    // Three flat hops and one varied; and the transition back after fully flat windows.
    const auto feed = [&](Assembler& a, std::uint64_t hop, bool varied) {
        const emg::HopHeader h = header(hop);
        std::vector<std::int16_t> data = constant(h.nSamples, levels);
        if (varied)
            for (std::uint32_t i = 0; i < h.nSamples; ++i) data[i * kChannels] = static_cast<std::int16_t>(i % 7);
        return a.push(h, data.data());
    };
    Assembler a(kChannels, emg::maxHopSamples(kRate));
    std::string seen;
    // Hops 1..4 varied, 5..9 flat, 10..14 varied: windows end at hops 4..14.
    for (std::uint64_t k = 1; k <= 14; ++k) {
        if (feed(a, k, k <= 4 || k >= 10) != Push::Window) continue;
        seen += isFlat(a.samples(), a.nSamples(), kChannels) ? 'F' : 'v';
    }
    // Windows ending at 4..7 still hold a varied hop; 8 and 9 are flat; 10.. hold a varied hop again.
    expect(seen == "vvvvFFvvvvv", "flat: a window is flat only when all four hops are; one varied hop ends it (" + seen + ")");
    expect(!isFlat(a.samples(), 0, kChannels), "flat: no samples is not flat");
}

void q15() {
    using classifier::toQ15;
    struct Case {
        float score;
        std::uint32_t want;
    };
    const Case cases[] = {
        {0.0f, 0},     {1.0f, 32767},  {0.6f, 19660},  {0.5f, 16383},    {0.99999f, 32766},
        {1.5f, 32767}, {-0.25f, 0},    {1e-9f, 0},     {0.60005f, 19661},
    };
    for (const Case& c : cases)
        expect(toQ15(c.score) == c.want, "q15: " + std::to_string(c.score) + " gives " + n(c.want) + " (got " + n(toQ15(c.score)) + ")");
    const float zero = 0.0f;
    expect(toQ15(zero / zero) == 0, "q15: not a number gives 0");
}

// The gesture sent for each model class of a sequence, from a new process.
void hold() {
    struct Case {
        std::vector<std::uint32_t> classes, want;
        const char* what;
    };
    const Case cases[] = {
        {{5}, {0}, "wrist extension before any finger gesture sends rest"},
        {{2, 5, 5, 2}, {2, 2, 2, 2}, "wrist extension mid-grip sends the grip gesture"},
        {{2, 0, 5}, {2, 0, 0}, "rest counts as the last gesture"},
        {{2, 6, 5, 7}, {2, 6, 2, 7}, "a class above wrist extension is passed through and not remembered"},
        {{5, 3, 5, 4, 5}, {0, 3, 3, 4, 4}, "the newest finger gesture is the one held"},
    };
    expect(classifier::kWristClass == 5, "hold: wrist extension is class 5 (got " + n(classifier::kWristClass) + ")");
    for (const Case& c : cases) {
        classifier::Hold h;
        std::string got, want;
        for (std::size_t i = 0; i < c.classes.size(); ++i) {
            got += n(h.gesture(c.classes[i])) + " ";
            want += n(c.want[i]) + " ";
        }
        expect(got == want, std::string("hold: ") + c.what + " (want " + want + "got " + got + ")");
    }
}

}  // namespace

int main() {
    windows();
    receiptIds();
    flat();
    q15();
    hold();
    if (failures != 0) {
        printf("classifier_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("classifier_test: %d expectation(s) hold\n", checks);
    return 0;
}
