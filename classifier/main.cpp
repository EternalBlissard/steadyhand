// classifier: the untrusted producer of the real pipeline. Reads hops from /dev/emg, scores
// the last four contiguous hops with the exported model (common/model.h) and sends one
// msg::Command per scored window to the supervisor.
//
//   classifier [-d <start-delay-ms>] [-r <file>.sent] [-w <file>.windows] [-s <after>:<ms>]
//
// Start and restart: the open lands on the live head (the resource manager skips what was
// buffered before). Four contiguous new hops are collected before the first prediction; after
// that every new hop gives one window (hops k-3..k) and one command.
//
// Gap (a hop number that does not follow, or a rise in the hop's overrun count): the window
// is dropped, the device is closed and opened again, which discards the backlog and lands on
// the live head, and four new hops are collected. A hop with kSegmentStart (join, wrap or
// rewind of the replay) starts a new window at that hop, without a reopen. Nothing is sent
// while a window is being collected; the supervisor's deadline covers that time.
//
// Flatline: a complete window in which every channel is constant is not scored and nothing is
// sent for it; no rest gesture is made up. This detects an exactly flat full window only, not
// absence of movement, a valid rest, a failure of some channels, or noise.
//
// Command: gesture is the model's class index, except for wrist extension (class 5): then it is
// the last class below 5 this process predicted, rest (0) included, or rest if there was none
// yet (classifier/hold.h). A class above 5 is sent unchanged; the supervisor rejects it.
// confidence is the score of the model's class for this window as Q15, truncated, also when
// the gesture sent is a held one; predictions below the supervisor's floor are sent all the
// same. seq starts at 1 and rises by 1 per send.
// receiptId is the one the window's newest hop carries (HopHeader.receiptId, put there by
// emg-resmgr, 0 when the source registered nothing for it); the classifier cites it as it is
// and never asks for one. Citing it does not show that this window was used. A refused send
// (EPERM) or a reply without a run is counted and the loop goes on; any other MsgSend error
// ends the process.
//
// A stream with another channel count than the model's, or another rate than 2048 Hz: message
// on stderr, exit 1, nothing sent.
//
// Records, each line flushed as it is written (the process is ended with SIGKILL):
//   -r  the producer's format (fixtures/producer.cpp), for tests/check_senders.py:
//         S <seq>                             before the send
//         A <seq> <outcome> <runId> [<reply> <admission>]
//                                             after the reply; outcome refused, norun or run;
//                                             run adds the step reply and the msg::Admission number
//   -w  for tests/check_classifier.py:
//         O openHead openNs       every open: head sample then, CLOCK_MONOTONIC after open()
//         G hop reason            a window was dropped at this hop; reason overrun or segment
//         W firstHop lastHop firstSample nSamples sourceIndex status class confidence seq ageUs gesture
//       status is sent or flat; for flat, class, confidence, seq and gesture are `-`. class is
//       the model's class, gesture is what was sent. The W line is written before the send. ageUs: CLOCK_MONOTONIC just before the send (for flat: when
//       the window was found flat) minus the last hop's completedNs. The age is recorded and
//       never used as a limit.
//   -s  test hook: sleep <ms> once after <after> hops, without reading (forces an overrun).
//
// One line on stderr when the signal turns flat and when it stops being flat.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <vector>

#include <fcntl.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "../common/emg_stream.h"
#include "../common/messages.h"
#include "../common/model.h"
#include "features.h"
#include "hold.h"
#include "model_eval.h"
#include "window.h"

using namespace steadyhand;

namespace {

using ull = unsigned long long;

const std::uint32_t kRate = 2048;  // the rate the model's features were trained at

ull nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<ull>(ts.tv_sec) * 1000000000ull + static_cast<ull>(ts.tv_nsec);
}

void sleepMs(long ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

FILE* openRecord(const char* path) {
    if (path == nullptr) return nullptr;
    FILE* f = fopen(path, "w");
    if (f == nullptr) {
        fprintf(stderr, "classifier: %s: %s\n", path, strerror(errno));
        exit(1);
    }
    return f;
}

// Open the device at the live head and check that the stream is the model's. The resource
// manager may still be starting: the open is tried for 2 s.
int openStream(FILE* windows) {
    int fd = -1;
    for (int i = 0; i < 100 && fd == -1; ++i) {
        fd = open(emg::kDevicePath, O_RDONLY);
        if (fd == -1) sleepMs(20);
    }
    const ull openNs = nowNs();
    if (fd == -1) {
        fprintf(stderr, "classifier: open %s: %s\n", emg::kDevicePath, strerror(errno));
        exit(1);
    }
    emg::Info info{};
    if (devctl(fd, DCMD_EMG_INFO, &info, sizeof info, nullptr) != EOK) {
        fprintf(stderr, "classifier: info devctl failed\n");
        exit(1);
    }
    if (info.nChannels != model::kChannels || info.rate != kRate) {
        fprintf(stderr, "classifier: stream has %u channels at %u Hz; the model needs %u channels at %u Hz\n",
                info.nChannels, info.rate, model::kChannels, kRate);
        exit(1);
    }
    if (windows != nullptr) {
        fprintf(windows, "O %llu %llu\n", static_cast<ull>(info.openHead), openNs);
        fflush(windows);
    }
    return fd;
}

}  // namespace

int main(int argc, char** argv) {
    long delayMs = 0, sleepAfter = -1, sleepForMs = 0;
    const char* sentPath = nullptr;
    const char* windowsPath = nullptr;
    for (int opt; (opt = getopt(argc, argv, "d:r:w:s:")) != -1;) {
        if (opt == 'd') delayMs = atol(optarg);
        else if (opt == 'r') sentPath = optarg;
        else if (opt == 'w') windowsPath = optarg;
        else if (opt == 's') {
            if (sscanf(optarg, "%ld:%ld", &sleepAfter, &sleepForMs) != 2) return 2;
        } else return 2;
    }
    FILE* sent = openRecord(sentPath);
    FILE* windows = openRecord(windowsPath);
    sleepMs(delayMs);

    int coid = -1;
    for (int i = 0; i < 100 && coid == -1; ++i) {
        coid = name_open(msg::kSupervisorName, 0);
        if (coid == -1) sleepMs(20);
    }
    if (coid == -1) {
        fprintf(stderr, "classifier: name_open: %s\n", strerror(errno));
        return 1;
    }

    int fd = openStream(windows);
    classifier::Assembler window(model::kChannels, emg::maxHopSamples(kRate));
    std::vector<unsigned char> buffer(emg::maxRecordBytes(kRate, model::kChannels));
    std::vector<std::int16_t> samples(static_cast<std::size_t>(emg::maxHopSamples(kRate)) * model::kChannels);

    std::uint32_t seq = 0;
    long hopsRead = 0;
    bool flat = false;
    classifier::Hold hold;
    for (;;) {
        const ssize_t got = read(fd, buffer.data(), buffer.size());
        if (got == -1) {
            fprintf(stderr, "classifier: read: %s\n", strerror(errno));
            return 1;
        }
        emg::HopHeader h;
        if (static_cast<std::size_t>(got) < sizeof h) {
            fprintf(stderr, "classifier: read returned %zd bytes, less than a header\n", got);
            return 1;
        }
        std::memcpy(&h, buffer.data(), sizeof h);
        const std::size_t payload = static_cast<std::size_t>(h.nSamples) * h.nChannels * sizeof(std::int16_t);
        if (h.magic != emg::kHopMagic || h.nChannels != model::kChannels || h.nSamples == 0 ||
            h.nSamples > emg::maxHopSamples(kRate) || static_cast<std::size_t>(got) != sizeof h + payload) {
            fprintf(stderr, "classifier: malformed record: %zd bytes, magic %08x, %u samples, %u channels\n", got,
                    h.magic, h.nSamples, h.nChannels);
            return 1;
        }
        std::memcpy(samples.data(), buffer.data() + sizeof h, payload);
        ++hopsRead;

        const classifier::Push pushed = window.push(h, samples.data());
        if (pushed == classifier::Push::Gap) {
            if (windows != nullptr) {
                fprintf(windows, "G %llu overrun\n", static_cast<ull>(h.hop));
                fflush(windows);
            }
            close(fd);
            fd = openStream(windows);
            window.reset();
        } else if (pushed == classifier::Push::Segment) {
            if (windows != nullptr) {
                fprintf(windows, "G %llu segment\n", static_cast<ull>(h.hop));
                fflush(windows);
            }
        } else if (pushed == classifier::Push::Window) {
            const emg::HopHeader& first = window.first();
            const emg::HopHeader& last = window.last();
            const bool nowFlat = classifier::isFlat(window.samples(), window.nSamples(), model::kChannels);
            if (nowFlat != flat) {
                fprintf(stderr, "classifier: %s at hop %llu\n",
                        nowFlat ? "signal invalid: every channel constant over the whole window; nothing sent"
                                : "signal no longer flat",
                        static_cast<ull>(last.hop));
                flat = nowFlat;
            }
            if (nowFlat) {
                if (windows != nullptr) {
                    fprintf(windows, "W %llu %llu %llu %zu %llu flat - - - %llu -\n", static_cast<ull>(first.hop),
                            static_cast<ull>(last.hop), static_cast<ull>(first.firstSample), window.nSamples(),
                            static_cast<ull>(first.sourceIndex), (nowNs() - last.completedNs) / 1000);
                    fflush(windows);
                }
            } else {
                double features[model::kFeatures];
                float scores[model::kClasses];
                classifier::windowFeatures(window.samples(), window.nSamples(), model::kChannels, features);
                classifier::scores(features, scores);
                msg::Command m{};
                m.type = msg::kCommand;
                m.seq = ++seq;
                const std::uint32_t best = classifier::bestClass(scores);
                m.gesture = hold.gesture(best);
                m.confidence = classifier::toQ15(scores[best]);
                m.receiptId = last.receiptId;
                msg::CommandReply r{};
                const ull ageUs = (nowNs() - last.completedNs) / 1000;
                if (windows != nullptr) {
                    fprintf(windows, "W %llu %llu %llu %zu %llu sent %u %u %u %llu %u\n", static_cast<ull>(first.hop),
                            static_cast<ull>(last.hop), static_cast<ull>(first.firstSample), window.nSamples(),
                            static_cast<ull>(first.sourceIndex), best, m.confidence, m.seq, ageUs, m.gesture);
                    fflush(windows);
                }
                if (sent != nullptr) {
                    fprintf(sent, "S %u\n", m.seq);
                    fflush(sent);
                }
                if (MsgSend(coid, &m, sizeof m, &r, sizeof r) == -1) {
                    if (errno != EPERM) {
                        fprintf(stderr, "classifier %d: MsgSend: %s\n", static_cast<int>(getpid()), strerror(errno));
                        return 1;
                    }
                    if (sent != nullptr) {
                        fprintf(sent, "A %u refused 0\n", m.seq);
                        fflush(sent);
                    }
                } else if (sent != nullptr) {
                    if (r.run == msg::Run::Running) fprintf(sent, "A %u run %u %u %u\n", m.seq, r.runId, r.reply, static_cast<unsigned>(r.admission));
                    else fprintf(sent, "A %u norun %u\n", m.seq, r.runId);
                    fflush(sent);
                }
            }
        }

        if (hopsRead == sleepAfter) sleepMs(sleepForMs);
    }
}
