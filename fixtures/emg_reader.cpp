// Test reader for /dev/emg: reads hops and writes what each one said, one line per hop, for
// tests/check_emg_hops.py.
//
//   emg_reader -r <file>.hops [-c <hops>] [-s <after>:<ms>] [-w <after>] [-F <after>:<mode>]... [-i]
//
//   -c  hops to read (0, the default: until killed)
//   -s  sleep <ms> once after <after> hops, without reading: forces an overrun
//   -w  send the rewind devctl once after <after> hops
//   -F  send the sensor fault devctl once after <after> hops: mode 1 noise, 2 flatline, for 40
//       hops (common/emg_stream.h). At most four. What emg-resmgr answered goes to
//       <file>.hops.fault, one line each (the .hops file keeps its form for the checker):
//         F after mode set firstHop lastHop
//         F after mode refused errno
//   -i  write the receipt id of every hop's header (emg-resmgr -R; 0: none) to <file>.hops.ids,
//       one line `hop receiptId` per hop, flushed (the .hops file keeps its form here too)
//
// Lines, each flushed as it is written (the reader may be killed):
//   O openHead openNs                    the open: head sample then, CLOCK_MONOTONIC after open()
//   H hop firstSample nSamples sourceIndex flags overruns completedNs dataOk
//   W                                    rewind sent here
//   I headSample openHead overrunsTotal loops rate nChannels scaleMv     the info devctl, last
// dataOk is 1 when every sample equals the synthetic pattern of fixtures/scenario.cpp,
// (sourceIndex * 8 + channel) & 0x7fff with sourceIndex the sample's own file position.
// Otherwise 2 when the hop follows the flatline rule of a fault this reader set (every frame
// is the pattern's frame at the sourceIndex of that fault's first hop, which this reader must
// have read), 3 when it follows the noise rule (every sample is the pattern plus noiseAt() of
// its global index and channel, saturated: emg-resmgr/replay.h), else 0. The rule is judged
// from the samples alone, not from the hop number.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include "../common/emg_stream.h"
#include "../emg-resmgr/replay.h"   // noisy(): constexpr, nothing to link

using namespace steadyhand;

namespace {

unsigned long long nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<unsigned long long>(ts.tv_sec) * 1000000000ull + static_cast<unsigned long long>(ts.tv_nsec);
}

void sleepMs(long ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

using ull = unsigned long long;

const std::uint32_t kFaultHops = 40;

struct FaultPlan {
    long after = -1;
    long mode = 0;
};

std::int16_t pattern(std::uint64_t source, std::uint16_t ch) { return static_cast<std::int16_t>((source * 8 + ch) & 0x7fff); }

}  // namespace

int main(int argc, char** argv) {
    std::string report;
    long count = 0, sleepAfter = -1, sleepForMs = 0, rewindAfter = -1;
    std::vector<FaultPlan> faults;
    bool ids = false;
    for (int opt; (opt = getopt(argc, argv, "r:c:s:w:F:i")) != -1;) {
        if (opt == 'r') report = optarg;
        else if (opt == 'i') ids = true;
        else if (opt == 'c') count = std::strtol(optarg, nullptr, 10);
        else if (opt == 's') {
            if (sscanf(optarg, "%ld:%ld", &sleepAfter, &sleepForMs) != 2) return 2;
        } else if (opt == 'w') rewindAfter = std::strtol(optarg, nullptr, 10);
        else if (opt == 'F') {
            FaultPlan f;
            if (sscanf(optarg, "%ld:%ld", &f.after, &f.mode) != 2 || faults.size() == 4) return 2;
            faults.push_back(f);
        } else return 2;
    }
    if (report.empty()) {
        fprintf(stderr, "usage: emg_reader -r <file>.hops [-c <hops>] [-s <after>:<ms>] [-w <after>] [-F <after>:<mode>]... [-i]\n");
        return 2;
    }
    FILE* out = fopen(report.c_str(), "w");
    if (out == nullptr) {
        fprintf(stderr, "emg_reader: %s: %s\n", report.c_str(), strerror(errno));
        return 2;
    }

    FILE* faultOut = nullptr;
    if (!faults.empty() && (faultOut = fopen((report + ".fault").c_str(), "w")) == nullptr) {
        fprintf(stderr, "emg_reader: %s.fault: %s\n", report.c_str(), strerror(errno));
        return 2;
    }
    FILE* idsOut = nullptr;
    if (ids && (idsOut = fopen((report + ".ids").c_str(), "w")) == nullptr) {
        fprintf(stderr, "emg_reader: %s.ids: %s\n", report.c_str(), strerror(errno));
        return 2;
    }
    // Flatline faults this reader set: the first hop, and its sourceIndex once that hop was read.
    struct Flat {
        std::uint64_t firstHop;
        bool known;
        std::uint64_t source;
    };
    std::vector<Flat> flats;

    const int fd = open(emg::kDevicePath, O_RDONLY);
    const ull openNs = nowNs();
    if (fd == -1) {
        fprintf(stderr, "emg_reader: open %s: %s\n", emg::kDevicePath, strerror(errno));
        return 1;
    }
    emg::Info info{};
    if (devctl(fd, DCMD_EMG_INFO, &info, sizeof info, nullptr) != EOK) {
        fprintf(stderr, "emg_reader: info devctl failed\n");
        return 1;
    }
    fprintf(out, "O %llu %llu\n", static_cast<ull>(info.openHead), openNs);
    fflush(out);

    std::vector<unsigned char> buffer(emg::maxRecordBytes(info.rate, info.nChannels));
    for (long done = 0; count == 0 || done < count;) {
        const ssize_t got = read(fd, buffer.data(), buffer.size());
        if (got == -1) {
            fprintf(stderr, "emg_reader: read: %s\n", strerror(errno));
            return 1;
        }
        emg::HopHeader h;
        if (static_cast<std::size_t>(got) < sizeof h) {
            fprintf(stderr, "emg_reader: read returned %zd bytes, less than a header\n", got);
            return 1;
        }
        std::memcpy(&h, buffer.data(), sizeof h);
        const std::size_t payload = static_cast<std::size_t>(h.nSamples) * h.nChannels * sizeof(std::int16_t);
        if (h.magic != emg::kHopMagic || h.nChannels != info.nChannels || h.reserved != 0 || h.pad != 0 ||
            static_cast<std::size_t>(got) != sizeof h + payload) {
            fprintf(stderr, "emg_reader: malformed record: %zd bytes, magic %08x, %u samples, %u channels\n", got,
                    h.magic, h.nSamples, h.nChannels);
            return 1;
        }
        for (Flat& f : flats) {
            if (f.firstHop == h.hop) {
                f.known = true;
                f.source = h.sourceIndex;
            }
        }
        bool asFile = true, asNoise = true;
        std::vector<bool> asFlat(flats.size());
        for (std::size_t k = 0; k < flats.size(); ++k) asFlat[k] = flats[k].known;
        for (std::uint32_t i = 0; i < h.nSamples; ++i) {
            for (std::uint16_t ch = 0; ch < h.nChannels; ++ch) {
                std::int16_t v;
                std::memcpy(&v, buffer.data() + sizeof h + (static_cast<std::size_t>(i) * h.nChannels + ch) * 2, 2);
                const std::int16_t file = pattern(h.sourceIndex + i, ch);
                if (v != file) asFile = false;
                if (v != emg::noisy(file, h.firstSample + i, ch)) asNoise = false;
                for (std::size_t k = 0; k < flats.size(); ++k)
                    if (asFlat[k] && v != pattern(flats[k].source, ch)) asFlat[k] = false;
            }
        }
        int dataOk = asFile ? 1 : 0;
        for (std::size_t k = 0; k < flats.size() && dataOk == 0; ++k)
            if (asFlat[k]) dataOk = 2;
        if (dataOk == 0 && asNoise) dataOk = 3;
        fprintf(out, "H %llu %llu %u %llu %u %u %llu %d\n", static_cast<ull>(h.hop), static_cast<ull>(h.firstSample),
                h.nSamples, static_cast<ull>(h.sourceIndex), h.flags, h.overruns, static_cast<ull>(h.completedNs),
                dataOk);
        fflush(out);
        if (idsOut != nullptr) {
            fprintf(idsOut, "%llu %llu\n", static_cast<ull>(h.hop), static_cast<ull>(h.receiptId));
            fflush(idsOut);
        }
        ++done;
        if (done == sleepAfter) sleepMs(sleepForMs);
        if (done == rewindAfter) {
            if (devctl(fd, DCMD_EMG_REWIND, nullptr, 0, nullptr) != EOK) {
                fprintf(stderr, "emg_reader: rewind devctl failed\n");
                return 1;
            }
            fprintf(out, "W\n");
            fflush(out);
        }
        for (const FaultPlan& f : faults) {
            if (done != f.after) continue;
            emg::FaultIo io{};
            io.request = emg::FaultRequest{static_cast<std::uint32_t>(f.mode), kFaultHops};
            const int rc = devctl(fd, DCMD_EMG_FAULT, &io, sizeof io, nullptr);
            if (rc == EOK) {
                fprintf(faultOut, "F %ld %ld set %llu %llu\n", f.after, f.mode, static_cast<ull>(io.reply.firstHop),
                        static_cast<ull>(io.reply.lastHop));
                if (f.mode == static_cast<long>(emg::kFaultFlatline)) flats.push_back({io.reply.firstHop, false, 0});
            } else {
                fprintf(faultOut, "F %ld %ld refused %d\n", f.after, f.mode, rc);
            }
            fflush(faultOut);
        }
    }

    if (devctl(fd, DCMD_EMG_INFO, &info, sizeof info, nullptr) != EOK) {
        fprintf(stderr, "emg_reader: info devctl failed\n");
        return 1;
    }
    fprintf(out, "I %llu %llu %llu %llu %u %u %.17g\n", static_cast<ull>(info.headSample),
            static_cast<ull>(info.openHead), static_cast<ull>(info.overrunsTotal), static_cast<ull>(info.loops),
            info.rate, info.nChannels, info.scaleMv);
    fclose(out);
    close(fd);
    return 0;
}
