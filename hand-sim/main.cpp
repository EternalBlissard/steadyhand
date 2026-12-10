// hand-sim: the simulated hand and its force sensor. It takes the place of
// fixtures/force_fixture.cpp in the real pipeline and speaks the same Force / ForceReply
// messages.
//
//   hand-sim [-p <period-ms>] [-o <contact-angle>|none] [-r <report-file>] [-m <file>]
//            [-t <ipv4>:<port>]
//
// Every period it advances the plant by one step (hand-sim/plant.h), sends the force
// reading with a CLOCK_MONOTONIC timestamp and a strictly increasing sample number, and
// takes one complete copy of the actuator snapshot from the reply. A reply is used only
// after acceptReply() passed it; a refused reply changes nothing in the plant and is
// counted. A reply is not proof that the supervisor's targets were applied, and not every
// intermediate generation is applied: only the newest snapshot at each exchange.
//
// Reset handshake: when an accepted reply announces a pending run id the hand has not
// reset for, the plant goes to the rest pose and that id is sent as runEcho from the next
// sample on. Same rule at power-on. Until then a gripping hand keeps gripping. The first
// sample sent with a new echo prints the plant's joints and reading on stdout.
//
//   -p ms    send period, default 10
//   -o a     the object's contact angle in joint units (default 500); `none`: empty hand
//   -r f     the simulator's own record of what it sent, for tests/check_senders.py, in the
//            format of the force fixture: `S <sampleSeq>` before each send and
//            `A <sampleSeq> <outcome> <runId> <value>` after the reply, outcome refused,
//            waiting, failed or run. Each line is flushed at once, because the process is
//            ended with SIGKILL.
//   -m f     measurement record (tests/measure_report.py): after each exchange one line
//              M <sampleSeq> <timestampNs> <replyNs> <outcome> <runId> <generation>
//            timestampNs is the sample's own timestamp. replyNs is CLOCK_MONOTONIC when the
//            reply had been checked (for an accepted one: when hand-sim holds its snapshot).
//            outcome: run, waiting or failed (what the reply says about the run), with
//            `-unaccepted` appended when acceptReply() refused the reply; refused when the
//            supervisor refused the send (then runId and generation are 0). The line is written and
//            flushed after the reply, so it adds nothing to the sample's age. Without -m no
//            line is written and the extra clock reading is not made.
//   -t a:p   telemetry: a second thread connects to that address and sends one line per new
//            snapshot of the plant (hand-sim/telemetry.h). It only sends; this option is the
//            one thing it is told. Without -t there is no thread and no socket. The force
//            loop hands its snapshot over without waiting and never depends on the listener:
//            no listener, a slow one or a closed connection cost lines, nothing else. If the
//            thread cannot be started, one line says so and the force loop runs on.
//
// Reply length: the supervisor replies with status EOK, so MsgSend does not return the
// number of bytes. The reply buffer is larger than the message and filled with a marker
// byte before each send; the length is taken as the end of the last byte that changed. A
// reply whose own last bytes equal the marker is read as too short and refused: the error
// is on the safe side.
//
// Runs until killed.
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "../common/messages.h"
#include "plant.h"
#include "telemetry.h"

using namespace steadyhand;

namespace {

constexpr unsigned char kMarker = 0xA5;
constexpr std::size_t kReplySlack = 16;

std::uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

void sleepUntilNs(std::uint64_t t) {
    const timespec ts{static_cast<time_t>(t / 1000000000ull), static_cast<long>(t % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
}

}  // namespace

int main(int argc, char** argv) {
    long periodMs = 10;
    const char* reportPath = nullptr;
    const char* measPath = nullptr;
    sim::Plant plant;
    sim::Target telemetryTo;
    bool wantTelemetry = false;
    for (int opt; (opt = getopt(argc, argv, "p:o:r:m:t:")) != -1;) {
        if (opt == 'p') {
            periodMs = atol(optarg);
        } else if (opt == 'o') {
            if (strcmp(optarg, "none") == 0) {
                plant.hasObject = false;
            } else {
                char* end = nullptr;
                const long angle = strtol(optarg, &end, 10);
                if (end == optarg || *end != '\0' || angle < 0 || angle > 900) {
                    fprintf(stderr, "hand-sim: -o wants an angle 0..900 or `none`\n");
                    return 2;
                }
                plant.contact = static_cast<std::uint32_t>(angle);
            }
        } else if (opt == 'r') {
            reportPath = optarg;
        } else if (opt == 'm') {
            measPath = optarg;
        } else if (opt == 't') {
            if (!sim::parseTarget(optarg, telemetryTo)) {
                fprintf(stderr, "hand-sim: -t wants <ipv4>:<port>, as in 10.0.2.2:9200\n");
                return 2;
            }
            wantTelemetry = true;
        } else {
            return 2;
        }
    }
    if (periodMs < 1) {
        fprintf(stderr, "hand-sim: -p wants a period of at least 1 ms\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    FILE* report = nullptr;
    if (reportPath != nullptr && (report = fopen(reportPath, "w")) == nullptr) {
        fprintf(stderr, "hand-sim: %s: %s\n", reportPath, strerror(errno));
        return 1;
    }
    FILE* meas = nullptr;
    if (measPath != nullptr && (meas = fopen(measPath, "w")) == nullptr) {
        fprintf(stderr, "hand-sim: %s: %s\n", measPath, strerror(errno));
        return 1;
    }

    int coid = -1;
    for (int i = 0; i < 100 && coid == -1; ++i) {
        coid = name_open(msg::kSupervisorName, 0);
        if (coid == -1) usleep(20000);
    }
    if (coid == -1) {
        fprintf(stderr, "hand-sim: name_open: %s\n", strerror(errno));
        return 1;
    }

    // A connection the listener closed must cost a line, never the process.
    signal(SIGPIPE, SIG_IGN);
    static sim::Slot slot;
    if (wantTelemetry && !sim::startTelemetry(slot, telemetryTo)) {
        fprintf(stderr, "hand-sim: telemetry could not be started; running without it\n");
        wantTelemetry = false;
    }

    msg::ForceReply applied{};  // the last accepted reply
    bool haveReply = false;
    std::uint32_t sample = 0;
    std::uint32_t echo = 0;  // newest pending run id the plant has reset for
    std::uint32_t sentEcho = 0;  // runEcho of the previous sample
    long refusedReplies = 0;
    const std::uint64_t periodNs = static_cast<std::uint64_t>(periodMs) * 1000000ull;
    std::uint64_t next = nowNs();

    for (;;) {
        msg::Force m{};
        m.type = msg::kForce;
        m.sampleSeq = ++sample;
        m.runEcho = echo;
        // The record is written before the plant step and the timestamp, so the file write
        // does not add to the sample's age.
        if (report != nullptr) {
            fprintf(report, "S %u\n", m.sampleSeq);
            fflush(report);
        }
        m.value = sim::stepPlant(plant);
        if (m.runEcho != sentEcho) {
            // Test evidence that a trial starts from rest: the plant as it is, after this
            // sample's step. Printed before the timestamp, so it does not add to the age.
            sentEcho = m.runEcho;
            printf("hand-sim: first sample with echo %u: seq %u joints %u %u %u %u %u force %u\n", m.runEcho,
                   m.sampleSeq, plant.joints[0], plant.joints[1], plant.joints[2], plant.joints[3], plant.joints[4],
                   plant.force);
        }
        m.timestampNs = nowNs();

        unsigned char buf[sizeof(msg::ForceReply) + kReplySlack];
        memset(buf, kMarker, sizeof buf);
        if (MsgSend(coid, &m, sizeof m, buf, sizeof buf) == -1) {
            if (errno != EPERM) {
                fprintf(stderr, "hand-sim: MsgSend: %s\n", strerror(errno));
                return 1;
            }
            // Not the authorized force source (yet): nothing to apply.
            if (meas != nullptr) {
                fprintf(meas, "M %u %llu %llu refused 0 0\n", m.sampleSeq,
                        static_cast<unsigned long long>(m.timestampNs), static_cast<unsigned long long>(nowNs()));
                fflush(meas);
            }
            if (report != nullptr) {
                fprintf(report, "A %u refused 0 %u\n", m.sampleSeq, m.value);
                fflush(report);
            }
        } else {
            long len = static_cast<long>(sizeof buf);
            while (len > 0 && buf[len - 1] == kMarker) --len;
            msg::ForceReply r{};
            memcpy(&r, buf, sizeof r);
            if (report != nullptr) {
                // What the supervisor said about this sample, also when the snapshot in the
                // same reply is refused below.
                const char* outcome = r.run == msg::Run::Running ? "run"
                                      : r.run == msg::Run::Failed ? "failed" : "waiting";
                fprintf(report, "A %u %s %u %u\n", m.sampleSeq, outcome, r.runId, m.value);
                fflush(report);
            }
            const bool accepted = sim::acceptReply(haveReply ? &applied : nullptr, buf, len);
            if (meas != nullptr) {
                const std::uint64_t replyNs = nowNs();
                const char* outcome = r.run == msg::Run::Running ? "run"
                                      : r.run == msg::Run::Failed ? "failed" : "waiting";
                fprintf(meas, "M %u %llu %llu %s%s %u %u\n", m.sampleSeq, static_cast<unsigned long long>(m.timestampNs),
                        static_cast<unsigned long long>(replyNs), outcome, accepted ? "" : "-unaccepted", r.runId,
                        r.generation);
                fflush(meas);
            }
            if (accepted) {
                applied = r;
                haveReply = true;
                sim::apply(plant, r);
                if (r.run == msg::Run::WaitingForForce && r.pendingRunId != 0 && r.pendingRunId != echo) {
                    // A new trial: back to the rest pose, let go, then echo the id.
                    sim::reset(plant);
                    echo = r.pendingRunId;
                    printf("hand-sim: reset for pending run %u (sample %u was sent before it)\n", echo, sample);
                }
            } else {
                ++refusedReplies;
                if (refusedReplies <= 5 || refusedReplies % 100 == 0)
                    printf("hand-sim: reply refused, %ld so far (%ld bytes, run %u gen %u)\n", refusedReplies, len,
                           r.runId, r.generation);
            }
        }

        if (wantTelemetry) {
            sim::Snapshot snap;
            snap.sampleSeq = m.sampleSeq;
            snap.timestampNs = m.timestampNs;
            snap.runEcho = m.runEcho;
            if (haveReply) {
                snap.runId = applied.runId;
                snap.run = applied.run;
                snap.generation = applied.generation;
            }
            for (int i = 0; i < 5; ++i) {
                snap.joints[i] = plant.joints[i];
                snap.targets[i] = plant.targets[i];
            }
            snap.force = plant.force;
            snap.limit = plant.limit;
            snap.driven = plant.driven;
            snap.hasObject = plant.hasObject;
            snap.contact = plant.contact;
            snap.refused = static_cast<std::uint64_t>(refusedReplies);
            slot.publish(snap);  // never waits
        }

        // Fixed cadence. After a stop longer than a period the schedule starts again from
        // now: no burst of late samples.
        next += periodNs;
        const std::uint64_t now = nowNs();
        if (next <= now) next = now + periodNs;
        sleepUntilNs(next);
    }
}
