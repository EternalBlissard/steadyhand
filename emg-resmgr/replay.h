// The replay behind /dev/emg, without any QNX call: which hops exist, which of them a
// reader gets next, where each one lies in the file, and which hops carry a sensor fault and
// what their samples are then. emg-resmgr/main.cpp adds the clock,
// the path and the messages; tests/emg_replay_test.cpp runs this part on the host.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../common/emg_stream.h"

namespace steadyhand::emg {

inline constexpr std::size_t kFileHeaderBytes = 32;
inline constexpr std::size_t kDefaultRingHops = 8;  // chosen value; margin: docs/qemu-timing.md, Limits chosen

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
    // Hops handed to this open, the newest included, that are consecutive hop numbers with no
    // overrun skip between them and none but the oldest carrying kSegmentStart; counted up to
    // kHopsPerWindow. 0 before the first hop.
    std::uint32_t contiguous = 0;
};

// True when the hop nextHop() returned last for this cursor completes a window for this open:
// it and the three hops handed out before it are consecutive, without an overrun skip, and
// none of the last three carries kSegmentStart. The same rule as classifier::Assembler
// (classifier/window.cpp) applies to what it reads, with one difference that a reader cannot
// see: after an overrun skip the first hop handed out counts as the first of the next four
// here, while the classifier drops it and opens again. Only such a hop may be registered with
// the supervisor (a source receipt); nextHop() hands each hop to an open once, so there is at
// most one registration per hop and open.
inline bool completesWindow(const Cursor& c) { return c.contiguous >= kHopsPerWindow; }

// ---- Sensor faults (DCMD_EMG_FAULT, common/emg_stream.h) ---------------------------------

// Noise: +-200 counts is +-100 uV at the recordings' 0.5 uV per count, about ten times the rest
// median of docs/noise-floor.md. The seed is fixed: no caller chooses it.
inline constexpr std::int32_t kNoiseCounts = 200;
inline constexpr std::uint64_t kNoiseSeed = 0x5eed0e3605eed0e3ull;

// The noise for one sample: an integer in [-kNoiseCounts, +kNoiseCounts], every value about
// equally likely. A pure function of the seed, the sample's global index (not its file
// position) and the channel. There is no generator state: a rewind, a wrap, a second reader or
// a second call change nothing.
constexpr std::int32_t noiseAt(std::uint64_t globalSample, std::uint32_t channel) {
    std::uint64_t z = kNoiseSeed + globalSample * 0x9e3779b97f4a7c15ull + (channel + 1) * 0xd1b54a32d192ed03ull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z ^= z >> 31;
    return static_cast<std::int32_t>(z % static_cast<std::uint64_t>(2 * kNoiseCounts + 1)) - kNoiseCounts;
}

// File sample plus its noise, saturated to int16.
constexpr std::int16_t noisy(std::int16_t fileValue, std::uint64_t globalSample, std::uint32_t channel) {
    const std::int32_t v = fileValue + noiseAt(globalSample, channel);
    return static_cast<std::int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

// The newest fault. It is kept after its last hop: setFault() needs its range until those
// hops have left the ring.
struct Fault {
    std::uint32_t mode = 0;         // 0: none was ever set
    std::uint64_t firstHop = 0;
    std::uint64_t lastHop = 0;
    std::uint64_t flatSource = 0;   // flatline: file position of the first frame of hop firstHop,
    bool flatKnown = false;         // known once that hop is complete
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
    Fault fault;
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
// Keeps c.contiguous (see completesWindow()).
const HopMeta* nextHop(Replay& r, Cursor& c);

// Source position 0 from the first hop boundary at or after the call whose global sample index
// is a multiple of alignSamples(rate): up to five hops later at 2048 Hz. Every hop then has
// firstSample % alignSamples == sourceIndex % alignSamples. A second call while one is pending
// changes nothing.
void rewind(Replay& r);

enum class FaultResult : std::uint8_t { Set, Invalid, Busy };

// Call after advance(). Set: hops hopsDone + 1 to hopsDone + hops carry the fault; `reply` has
// the two numbers. Invalid: a mode that is not kFaultNoise or kFaultFlatline, 0 hops or more
// than kFaultMaxHops. Busy: an earlier fault's last hop is not out of the ring yet
// (hopsDone < lastHop + ring size). Invalid and Busy change nothing.
FaultResult setFault(Replay& r, std::uint32_t mode, std::uint32_t hops, FaultReply& reply);

// The fault mode hop `hop` carries, or 0.
std::uint32_t faultOf(const Replay& r, std::uint64_t hop);

// The samples a reader gets for hop `m` if it carries a fault: writes m.nSamples frames of
// r.file.nChannels to `out` and returns true. Returns false, `out` untouched, for a hop without
// a fault: it goes out as in the file. `fileSamples` is the whole file, interleaved. Changes
// nothing in `r`: the same hop gives the same samples for every reader and every call.
bool applyFault(const Replay& r, const HopMeta& m, const std::int16_t* fileSamples, std::int16_t* out);

// `overruns`: the open's count when the hop was handed out. `receiptId`: 0, or the id the
// supervisor gave for the window this hop completes for this open.
HopHeader makeHeader(const Replay& r, const HopMeta& m, std::uint32_t overruns, std::uint64_t receiptId);
Info makeInfo(const Replay& r, const Cursor& c);

}  // namespace steadyhand::emg
