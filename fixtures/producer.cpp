// Scripted command producer: a stand-in for the classifier, and a regression fixture.
//
//   producer [-d <start-delay-ms>] [-s <first-seq>] [-x <n>] [-r <report-file>] <segment>...
//
// A segment is gesture:count:period_ms[:confidence]. count 0 means "until killed".
// -x n: exit once n commands in a row were refused as unauthorized (the session ended).
// -r file: the producer's own record of what it sent, for tests/check_senders.py. One line
//   before each send, `S <seq>`, and one after the reply, `A <seq> <outcome> <runId>`, with
//   outcome refused, norun or run; `run` (the reply said Running) adds the step reply value.
//   Each line is flushed at once, because the scenario runner ends this process with SIGKILL.
// Prints one summary line on exit.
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

void sleepMs(long ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    long delayMs = 0, refusedLimit = 0;
    std::uint32_t seq = 1;
    const char* reportPath = nullptr;
    for (int opt; (opt = getopt(argc, argv, "d:s:x:r:")) != -1;) {
        if (opt == 'd') delayMs = atol(optarg);
        else if (opt == 's') seq = static_cast<std::uint32_t>(atol(optarg));
        else if (opt == 'x') refusedLimit = atol(optarg);
        else if (opt == 'r') reportPath = optarg;
        else return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    FILE* report = nullptr;
    if (reportPath != nullptr && (report = fopen(reportPath, "w")) == nullptr) {
        fprintf(stderr, "producer: %s: %s\n", reportPath, strerror(errno));
        return 1;
    }
    sleepMs(delayMs);

    int coid = -1;
    for (int i = 0; i < 100 && coid == -1; ++i) {
        coid = name_open(msg::kSupervisorName, 0);
        if (coid == -1) sleepMs(20);
    }
    if (coid == -1) {
        fprintf(stderr, "producer: name_open: %s\n", strerror(errno));
        return 1;
    }

    long sent = 0, accepted = 0, pending = 0, rejected = 0, noRun = 0, refused = 0, refusedRun = 0;
    for (int a = optind; a < argc; ++a) {
        unsigned gesture = 0, confidence = 32767;
        long count = 0, periodMs = 20;
        if (sscanf(argv[a], "%u:%ld:%ld:%u", &gesture, &count, &periodMs, &confidence) < 3) {
            fprintf(stderr, "producer: bad segment %s\n", argv[a]);
            return 2;
        }
        for (long k = 0; count == 0 || k < count; ++k) {
            msg::Command m{};
            m.type = msg::kCommand;
            m.seq = seq++;
            m.gesture = gesture;
            m.confidence = confidence;
            msg::CommandReply r{};
            ++sent;
            if (report != nullptr) {
                fprintf(report, "S %u\n", m.seq);
                fflush(report);
            }
            if (MsgSend(coid, &m, sizeof m, &r, sizeof r) == -1) {
                if (errno != EPERM) {
                    fprintf(stderr, "producer %d: MsgSend: %s\n", static_cast<int>(getpid()), strerror(errno));
                    return 1;
                }
                ++refused;
                if (report != nullptr) {
                    fprintf(report, "A %u refused 0\n", m.seq);
                    fflush(report);
                }
                if (refusedLimit > 0 && ++refusedRun >= refusedLimit) goto done;
            } else {
                refusedRun = 0;
                if (r.run != msg::Run::Running) ++noRun;
                else if (r.reply == 1) ++accepted;
                else if (r.reply == 2) ++pending;
                else ++rejected;
                if (report != nullptr) {
                    if (r.run == msg::Run::Running) fprintf(report, "A %u run %u %u\n", m.seq, r.runId, r.reply);
                    else fprintf(report, "A %u norun %u\n", m.seq, r.runId);
                    fflush(report);
                }
            }
            sleepMs(periodMs);
        }
    }
done:
    printf("producer %d: sent %ld, accepted %ld, pending %ld, rejected %ld, no-run %ld, refused %ld\n",
           static_cast<int>(getpid()), sent, accepted, pending, rejected, noRun, refused);
    return 0;
}
