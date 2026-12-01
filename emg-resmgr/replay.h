// The replay behind /dev/emg, without any QNX call: which hops exist, which of them a
// reader gets next, and where each one lies in the file. emg-resmgr/main.cpp adds the clock,
// the path and the messages; tests/emg_replay_test.cpp runs this part on the host.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../common/emg_stream.h"

namespace steadyhand::emg {

inline constexpr std::size_t kFileHeaderBytes = 32;
inline constexpr std::size_t kDefaultRingHops = 8;  // PROVISIONAL: the size is chosen with the flood measurements

// The header of an `.emg` file (ml/emg_format.py).
struct FileHeader {
    std::uint16_t nChannels = 0;
    std::uint32_t rate = 0;
    double scaleMv = 0;
    std::uint64_t nSamples = 0;  // frames
};

// The functions below that return a string return "" on success and the reason otherwise.

// Same rules as read_emg(): magic, version 1, nonzero channels and rate, scale > 0, and
// `fileBytes` (the size of the whole file) exactly what the header implies.
std::string parseHeader(const unsigned char* bytes, std::size_t available, std::uint64_t fileBytes, FileHeader& out);

// Read and check a whole file.
std::string loadFile(const std::string& path, FileHeader& header, std::vector<std::int16_t>& samples);

// One sample offset per line; blank lines and lines starting with '#' are skipped.
std::string parseJoins(const std::string& text, std::vector<std::uint64_t>& joins);
std::string loadJoins(const std::string& path, std::vector<std::uint64_t>& joins);

struct HopMeta {
    std::uint64_t hop = 0;
    std::uint64_t firstSample = 0;
    std::uint64_t sourceIndex = 0;
    std::uint64_t completedNs = 0;
    std::uint32_t nSamples = 0;
    std::uint32_t flags = 0;
};

// One open's place in the stream.
struct Cursor {
    std::uint64_t next = 0;      // the hop number the next read returns
    std::uint64_t openHead = 0;  // samples produced when the open was made
    std::uint32_t overruns = 0;  // hops this open lost
};

struct Replay {
    FileHeader file;
    std::vector<std::uint64_t> joins;  // sorted
    std::vector<HopMeta> ring;         // hop k is at ring[k % ring.size()]
    std::uint64_t head = 0;            // samples produced (global)
    std::uint64_t hopsDone = 0;        // complete hops
    std::uint64_t sourcePos = 0;       // file position of the first sample of hop hopsDone + 1
    std::uint64_t loops = 0;
    std::uint64_t overrunsTotal = 0;
    bool startNext = true;             // hop hopsDone + 1 gets kSegmentStart
    bool rewindPending = false;
};

// Refuses a rate with hops shorter than one sample, an empty file, a ring of 0 hops, and a
// file length or a join that is not a multiple of alignSamples(rate) or lies outside the file.
std::string init(Replay& r, const FileHeader& file, std::vector<std::uint64_t> joins, std::size_t ringHops);

// `dueSamples` samples have been produced by `nowNs` (a total, not a step). Completes every
// hop that ends at or before it. A smaller total than before changes nothing.
void advance(Replay& r, std::uint64_t dueSamples, std::uint64_t nowNs);

// A cursor at the live head: the first hop whose first sample is at or after the head.
Cursor openCursor(const Replay& r);

// The hop the cursor is due, or nullptr if it is not complete yet. A cursor older than the
// ring moves to the oldest hop held and its overrun count grows by the hops skipped.
const HopMeta* nextHop(Replay& r, Cursor& c);

// Source position 0 from the first hop boundary at or after the call whose global sample index
// is a multiple of alignSamples(rate): up to five hops later at 2048 Hz. Every hop then has
// firstSample % alignSamples == sourceIndex % alignSamples. A second call while one is pending
// changes nothing.
void rewind(Replay& r);

HopHeader makeHeader(const Replay& r, const HopMeta& m, const Cursor& c);
Info makeInfo(const Replay& r, const Cursor& c);

}  // namespace steadyhand::emg
