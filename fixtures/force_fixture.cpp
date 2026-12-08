// Force fixture: a stand-in for the hand simulator's force sensor.
//
//   force_fixture [-p <period-ms>] [-f <n>] [-b <n>] [-s] [-r <report-file>]
//
// Every period it sends one timestamped force sample and takes one complete copy of the
// actuator snapshot from the reply. The simulated grip is deliberately crude: when the
// commanded finger targets are mostly closed and a force limit is granted, the hand is
// squeezing an object; otherwise it reads zero.
//
// Reset handshake: when a reply announces a pending run id the fixture has not reset for,
// it resets the simulated grip to rest and sends that id as runEcho from the next sample on.
//
//   -f n   send sample number n with a timestamp one second in the future
//   -b n   send sample number n with the previous sample number again
//   -s     sticky grip: once squeezing, the force stays high whatever the supervisor
//          commands, until the fixture resets for a pending run. A supervisor that starts
//          a run without waiting for the reset then starts it on a gripping reading.
//
//   -r f   the fixture's own record of what it sent, for tests/check_senders.py. One line
//          before each send, `S <sampleSeq>`, and one after the reply,
//          `A <sampleSeq> <outcome> <runId> <value>`, with outcome refused, waiting, failed
//          or run (the reply said Running). Each line is flushed at once, because the
//          fixture is ended with SIGKILL.
//
// Runs until killed. Reports anything inconsistent in a reply and counts it.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "../common/messages.h"

using namespace steadyhand;

namespace {

constexpr std::uint32_t kClosedMean = 600;  // mean finger target that counts as closed
constexpr std::uint32_t kGripForce = 400;

std::uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

}  // namespace

int main(int argc, char** argv) {
    long periodMs = 10, futureAt = -1, repeatAt = -1;
    bool sticky = false;
    const char* reportPath = nullptr;
    for (int opt; (opt = getopt(argc, argv, "p:f:b:sr:")) != -1;) {
        if (opt == 'p') periodMs = atol(optarg);
        else if (opt == 'f') futureAt = atol(optarg);
        else if (opt == 'b') repeatAt = atol(optarg);
        else if (opt == 's') sticky = true;
        else if (opt == 'r') reportPath = optarg;
        else return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    FILE* report = nullptr;
    if (reportPath != nullptr && (report = fopen(reportPath, "w")) == nullptr) {
        fprintf(stderr, "force_fixture: %s: %s\n", reportPath, strerror(errno));
        return 1;
    }

    int coid = -1;
    for (int i = 0; i < 100 && coid == -1; ++i) {
        coid = name_open(msg::kSupervisorName, 0);
        if (coid == -1) usleep(20000);
    }
    if (coid == -1) {
        fprintf(stderr, "force_fixture: name_open: %s\n", strerror(errno));
        return 1;
    }

    msg::ForceReply applied{};  // the snapshot the simulated hand is acting on
    bool haveSnapshot = false;
    std::uint32_t sample = 0;
    std::uint32_t echo = 0;  // newest pending run id the simulated hand has reset for
    bool stuck = false;      // sticky grip: squeezing until the next reset
    long badReplies = 0;

    for (;;) {
        std::uint32_t value = 0;
        if (haveSnapshot && applied.run == msg::Run::Running && applied.forceLimit > 0) {
            std::uint32_t sum = 0;
            for (std::uint32_t t : applied.targets) sum += t;
            if (sum / 5 >= kClosedMean) value = kGripForce < applied.forceLimit ? kGripForce : applied.forceLimit;
        }
        if (sticky && value > 0) stuck = true;
        if (stuck) value = kGripForce;

        msg::Force m{};
        m.type = msg::kForce;
        m.sampleSeq = ++sample;
        m.value = value;
        m.runEcho = echo;
        if (static_cast<long>(sample) == repeatAt) m.sampleSeq = sample - 1;
        // The record is written before the timestamp is taken, so the file write does not
        // add to the sample's age.
        if (report != nullptr) {
            fprintf(report, "S %u\n", m.sampleSeq);
            fflush(report);
        }
        m.timestampNs = nowNs();
        if (static_cast<long>(sample) == futureAt) m.timestampNs += 1000000000ull;

        msg::ForceReply r{};
        const long got = MsgSend(coid, &m, sizeof m, &r, sizeof r);
        if (got == -1) {
            if (errno != EPERM) {
                fprintf(stderr, "force_fixture: MsgSend: %s\n", strerror(errno));
                return 1;
            }
            if (report != nullptr) {
                fprintf(report, "A %u refused 0 %u\n", m.sampleSeq, m.value);
                fflush(report);
            }
        } else {
            if (report != nullptr) {
                const char* outcome = r.run == msg::Run::Running ? "run"
                                      : r.run == msg::Run::Failed ? "failed" : "waiting";
                fprintf(report, "A %u %s %u %u\n", m.sampleSeq, outcome, r.runId, m.value);
                fflush(report);
            }
            // Take the snapshot only if it is whole and consistent with the last one.
            bool ok = true;
            if (haveSnapshot && r.runId < applied.runId) ok = false;
            if (haveSnapshot && r.runId == applied.runId && r.generation < applied.generation) ok = false;
            if (r.run != msg::Run::Running && r.forceLimit != 0) ok = false;
            if (static_cast<unsigned>(r.run) > 2) ok = false;
            if (ok) {
                applied = r;
                haveSnapshot = true;
                if (r.run == msg::Run::WaitingForForce && r.pendingRunId != 0 && r.pendingRunId != echo) {
                    // A new trial: the hand goes back to the rest pose and lets go.
                    stuck = false;
                    echo = r.pendingRunId;
                    printf("force_fixture: reset for pending run %u (sample %u was sent before it)\n", echo,
                           sample);
                }
            } else if (++badReplies <= 5) {
                printf("force_fixture: inconsistent reply ignored (run %u gen %u)\n", r.runId, r.generation);
            }
        }
        usleep(static_cast<useconds_t>(periodMs) * 1000);
    }
}
