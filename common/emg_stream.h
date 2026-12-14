// What a reader of /dev/emg gets (emg-resmgr serves it, the classifier reads it).
//
// One read() returns one complete hop: a HopHeader, then nSamples * nChannels int16 counts,
// interleaved by channel. A buffer smaller than maxRecordBytes() is refused with EINVAL.
//
// Hop schedule, the same rule as boundary() in ml/features.py, on the global sample index
// (samples produced since the resource manager started), never on the file position:
//     b(k) = floor(k * rate * kHopMs / 1000),  hop k = samples [b(k-1), b(k)),  k >= 1
// At 2048 Hz hops are 102 or 103 samples and 5 hops are exactly 512 samples.
//
// No QNX headers here except for the devctl codes.
#pragma once

#include <cstddef>
#include <cstdint>

#ifdef __QNX__
#include <devctl.h>
#endif

namespace steadyhand::emg {

inline constexpr char kDevicePath[] = "/dev/emg";

inline constexpr std::uint32_t kHopMs = 50;
inline constexpr std::uint32_t kHopsPerWindow = 4;

inline constexpr std::uint32_t kHopMagic = 0x504f4845;  // "EHOP", little-endian

// HopHeader.flags. The first hop after a join, a wrap of the file or a rewind (and the very
// first hop): the samples before it in the stream are not its neighbours in the source.
inline constexpr std::uint32_t kSegmentStart = 1u << 0;

// b(k): the global index of the first sample after hop k.
constexpr std::uint64_t boundary(std::uint64_t k, std::uint32_t rateHz) {
    return k * rateHz * kHopMs / 1000;
}

// The longest hop at this rate, in samples.
constexpr std::uint32_t maxHopSamples(std::uint32_t rateHz) {
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(rateHz) * kHopMs + 999) / 1000);
}

// The shortest run of samples that is a whole number of hops from any hop boundary:
// b(k + n) = b(k) + alignSamples for some fixed n. 512 at 2048 Hz (5 hops).
constexpr std::uint32_t alignSamples(std::uint32_t rateHz) {
    std::uint64_t a = static_cast<std::uint64_t>(rateHz) * kHopMs, b = 1000;
    while (b != 0) {
        const std::uint64_t t = a % b;
        a = b;
        b = t;
    }
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(rateHz) * kHopMs / a);
}

struct HopHeader {
    std::uint32_t magic;         // kHopMagic
    std::uint32_t flags;         // kSegmentStart
    std::uint64_t hop;           // k, counted from 1 since the resource manager started
    std::uint64_t firstSample;   // b(k-1), global
    std::uint64_t sourceIndex;   // position in the replay file of the hop's first sample
    std::uint64_t completedNs;   // CLOCK_MONOTONIC when the hop's last sample was produced
    std::uint32_t nSamples;      // b(k) - b(k-1)
    std::uint16_t nChannels;
    std::uint16_t reserved;      // 0
    std::uint32_t overruns;      // hops dropped for this open so far
    std::uint32_t pad;           // 0
    std::uint64_t receiptId;     // the supervisor's id for the window this hop completes for this
                                 // reader (hops hop-3 .. hop), registered by emg-resmgr before the
                                 // hop went out; 0: this hop completes no registered window for
                                 // this reader. It shows that the window was available at
                                 // completedNs, never that a reader used it.
};
static_assert(sizeof(HopHeader) == 64, "HopHeader layout");

constexpr std::size_t maxRecordBytes(std::uint32_t rateHz, std::uint32_t nChannels) {
    return sizeof(HopHeader) + static_cast<std::size_t>(maxHopSamples(rateHz)) * nChannels * sizeof(std::int16_t);
}

// Reply of DCMD_EMG_INFO, for the calling open.
struct Info {
    std::uint64_t headSample;     // samples produced so far
    std::uint64_t openHead;       // headSample when this open was made
    std::uint64_t overrunsTotal;  // hops dropped, all opens together
    std::uint64_t loops;          // times the file wrapped
    std::uint32_t rate;           // Hz
    std::uint32_t nChannels;
    double scaleMv;               // millivolts per count
};
static_assert(sizeof(Info) == 48, "Info layout");

// DCMD_EMG_FAULT: for `hops` hops, starting with the next hop to complete, every reader gets
// altered samples in place of the file's. emg-resmgr ends the fault itself; there is no call
// that ends or extends one. Hop numbers, lengths, sourceIndex, flags, joins, wrap and rewind go
// on as without a fault, and nothing in HopHeader or Info marks a faulted hop: a reader is not
// told. Hops complete before the call stay as in the file.
//
//   kFaultNoise     file sample plus an integer in [-kNoiseCounts, +kNoiseCounts], saturated to
//                   int16: a pure function of a fixed seed, the sample's global index and the
//                   channel (noiseAt() in emg-resmgr/replay.h), so every reader, and a test on
//                   the host, gets the same value for the same sample.
//   kFaultFlatline  every frame is the first frame of the fault's first hop as in the file:
//                   each channel constant, at its own value.
//
// Refused: EINVAL for another mode, 0 hops or more than kFaultMaxHops; EBUSY until an earlier
// fault's last hop has left the ring (so a reader that lags inside the ring never sees a hop
// change between two faults).
//
// Who may send it, and the rewind: emg-resmgr compares the type id the kernel gives for the
// sender of each devctl (security policy, qnx/image/secpol/steadyhand.secpol) and answers
// EPERM, changing nothing, to any other. The fault: type `default` (an untyped process) and
// kTypeFaultSender, the launcher's. The rewind: type `default` only; no pipeline process.
// With no policy every process has type `default`. Reads and DCMD_EMG_INFO are not checked.
// KNOWN LIMIT: an untyped root process (the scenario harness, its fixtures, faultctl, an ssh
// login) can still send both, and so alter what every reader gets, one bounded fault after
// another.
inline constexpr char kTypeDefault[] = "default";
inline constexpr char kTypeFaultSender[] = "sh_launcher_t";  // launch::kLauncherType
inline constexpr std::uint32_t kFaultNoise = 1;
inline constexpr std::uint32_t kFaultFlatline = 2;
inline constexpr std::uint32_t kFaultMaxHops = 200;

inline const char* faultName(std::uint32_t mode) {
    return mode == kFaultNoise ? "noise" : mode == kFaultFlatline ? "flatline" : "?";
}

struct FaultRequest {
    std::uint32_t mode;  // kFaultNoise, kFaultFlatline
    std::uint32_t hops;  // 1..kFaultMaxHops
};
static_assert(sizeof(FaultRequest) == 8, "FaultRequest layout");

struct FaultReply {
    std::uint64_t firstHop;  // the first and the last hop that carry the fault
    std::uint64_t lastHop;
};
static_assert(sizeof(FaultReply) == 16, "FaultReply layout");

// The devctl's buffer: the request on the way in, the reply on the way out.
union FaultIo {
    FaultRequest request;
    FaultReply reply;
};
static_assert(sizeof(FaultIo) == 16, "FaultIo layout");

}  // namespace steadyhand::emg

#ifdef __QNX__
// Source position 0 from the first hop boundary at or after the request whose global sample
// index is a multiple of alignSamples(rate); global sample and hop numbers continue.
#define DCMD_EMG_REWIND __DION(_DCMD_MISC, 0x45)
#define DCMD_EMG_INFO __DIOF(_DCMD_MISC, 0x46, steadyhand::emg::Info)
#define DCMD_EMG_FAULT __DIOTF(_DCMD_MISC, 0x47, steadyhand::emg::FaultIo)
#endif
