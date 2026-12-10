// Scripted command producer: a stand-in for the classifier, and a regression fixture.
//
//   producer [-d <start-delay-ms>] [-s <first-seq>] [-x <n>] [-r <report-file>] [-R] <segment>...
//
// A segment is gesture:count:period_ms[:confidence[:receipt]]. count 0 means "until killed".
// -x n: exit once n commands in a row were refused as unauthorized (the session ended).
// -r file: the producer's own record of what it sent, for tests/check_senders.py. One line
//   before each send, `S <seq>`, and one after the reply, `A <seq> <outcome> <runId>`, with
//   outcome refused, norun or run; `run` (the reply said Running) adds the step reply value.
//   Each line is flushed at once, because the scenario runner ends this process with SIGKILL.
// -R: source receipts. This process also registers windows (msg::Receipt), which the
//   supervisor accepts only if the launcher named this pid as the source too. It is one
//   process in both roles: that shows the answers of the two rules, not that a source and a
//   producer are independent. Without -R nothing below applies and the record is as above.
//   With -R:
//   * the fifth segment field says which receipt each command of the segment cites:
//       f      register a window just before the command and cite it (fresh)
//       z      register a window just before the command, cite none (id 0)
//       p      the id the command before cited, again; nothing registered
//       w<ms>  register, wait <ms>, then cite
//       b      register two windows, cite the second; the first is kept for `k`
//       k      cite the window kept by `b`; nothing registered
//       e<n>   register <n> windows, cite the first of them
//       i<id>  cite this id; nothing registered
//     no field: cite none, register nothing;
//   * a segment `r:<what>` is one registration and no command: ok, same (the last hop number
//     again), future (stamped one second ahead), pid (readerPid is not this process), short
//     (a message of the wrong length);
//   * a window is one more hop number of this process, starting at 1, stamped with
//     CLOCK_MONOTONIC (the supervisor's clock) just before the registration is sent;
//   * the record has `G <n> <lastHop>` before each registration (n counts this process's
//     registrations) and `H <n> <result> <receiptId>` after, result `refused` (EPERM) or the
//     msg::Registered number; and a `run` answer ends with the msg::Admission number:
//     `A <seq> run <runId> <reply> <admission>`.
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

std::uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

enum class RegKind { Ok, Same, Future, Pid, Short };

int gCoid = -1;
FILE* gReport = nullptr;
std::uint64_t gHop = 0;  // the newest hop number this process registered or tried to
long gRegistrations = 0, gStored = 0, gNotStored = 0, gRegRefused = 0;

// One registration. Returns the receipt id, 0 when none was given.
std::uint64_t registerWindow(RegKind kind = RegKind::Ok) {
    msg::Receipt m{};
    m.type = msg::kReceipt;
    m.readerPid = kind == RegKind::Pid ? 1 : static_cast<std::int32_t>(getpid());
    if (kind != RegKind::Same) ++gHop;
    m.lastHop = gHop;
    const long n = ++gRegistrations;
    if (gReport != nullptr) {
        fprintf(gReport, "G %ld %llu\n", n, static_cast<unsigned long long>(m.lastHop));
        fflush(gReport);
    }
    const std::size_t len = kind == RegKind::Short ? sizeof m - sizeof m.newestNs : sizeof m;
    msg::ReceiptReply r{};
    m.newestNs = nowNs() + (kind == RegKind::Future ? 1000000000ull : 0);
    if (MsgSend(gCoid, &m, len, &r, sizeof r) == -1) {
        if (errno != EPERM) {
            fprintf(stderr, "producer %d: MsgSend (registration): %s\n", static_cast<int>(getpid()), strerror(errno));
            exit(1);
        }
        ++gRegRefused;
        if (gReport != nullptr) {
            fprintf(gReport, "H %ld refused 0\n", n);
            fflush(gReport);
        }
        return 0;
    }
    if (r.result == msg::Registered::Ok) ++gStored;
    else ++gNotStored;
    if (gReport != nullptr) {
        fprintf(gReport, "H %ld %u %llu\n", n, static_cast<unsigned>(r.result),
                static_cast<unsigned long long>(r.receiptId));
        fflush(gReport);
    }
    return r.receiptId;
}

}  // namespace

int main(int argc, char** argv) {
    long delayMs = 0, refusedLimit = 0;
    std::uint32_t seq = 1;
    const char* reportPath = nullptr;
    bool receipts = false;
    for (int opt; (opt = getopt(argc, argv, "d:s:x:r:R")) != -1;) {
        if (opt == 'd') delayMs = atol(optarg);
        else if (opt == 's') seq = static_cast<std::uint32_t>(atol(optarg));
        else if (opt == 'x') refusedLimit = atol(optarg);
        else if (opt == 'r') reportPath = optarg;
        else if (opt == 'R') receipts = true;
        else return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    FILE* report = nullptr;
    if (reportPath != nullptr && (report = fopen(reportPath, "w")) == nullptr) {
        fprintf(stderr, "producer: %s: %s\n", reportPath, strerror(errno));
        return 1;
    }
    gReport = report;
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

    gCoid = coid;

    long sent = 0, accepted = 0, pending = 0, rejected = 0, noRun = 0, refused = 0, refusedRun = 0;
    std::uint64_t lastCited = 0, kept = 0;
    for (int a = optind; a < argc; ++a) {
        if (receipts && strncmp(argv[a], "r:", 2) == 0) {
            const char* const what = argv[a] + 2;
            if (strcmp(what, "ok") == 0) registerWindow(RegKind::Ok);
            else if (strcmp(what, "same") == 0) registerWindow(RegKind::Same);
            else if (strcmp(what, "future") == 0) registerWindow(RegKind::Future);
            else if (strcmp(what, "pid") == 0) registerWindow(RegKind::Pid);
            else if (strcmp(what, "short") == 0) registerWindow(RegKind::Short);
            else {
                fprintf(stderr, "producer: bad segment %s\n", argv[a]);
                return 2;
            }
            continue;
        }
        unsigned gesture = 0, confidence = 32767;
        long count = 0, periodMs = 20;
        char cite[24] = "";
        const int fields = sscanf(argv[a], "%u:%ld:%ld:%u:%23s", &gesture, &count, &periodMs, &confidence, cite);
        const char how = cite[0];
        const unsigned long long citeArg = how != 0 ? strtoull(cite + 1, nullptr, 10) : 0;
        if (fields < 3 || (fields == 5 && (!receipts || strchr("fzpwbkei", how) == nullptr))) {
            fprintf(stderr, "producer: bad segment %s\n", argv[a]);
            return 2;
        }
        for (long k = 0; count == 0 || k < count; ++k) {
            msg::Command m{};
            m.type = msg::kCommand;
            m.gesture = gesture;
            m.confidence = confidence;
            if (how == 'f') {
                m.receiptId = registerWindow();
            } else if (how == 'z') {
                registerWindow();
            } else if (how == 'p') {
                m.receiptId = lastCited;
            } else if (how == 'w') {
                m.receiptId = registerWindow();
                sleepMs(static_cast<long>(citeArg));
            } else if (how == 'b') {
                kept = registerWindow();
                m.receiptId = registerWindow();
            } else if (how == 'k') {
                m.receiptId = kept;
            } else if (how == 'e') {
                for (unsigned long long i = 0; i < citeArg; ++i) {
                    const std::uint64_t id = registerWindow();
                    if (i == 0) m.receiptId = id;
                }
            } else if (how == 'i') {
                m.receiptId = citeArg;
            }
            lastCited = m.receiptId;
            m.seq = seq++;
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
                    if (r.run != msg::Run::Running) fprintf(report, "A %u norun %u\n", m.seq, r.runId);
                    else if (receipts) fprintf(report, "A %u run %u %u %u\n", m.seq, r.runId, r.reply, static_cast<unsigned>(r.admission));
                    else fprintf(report, "A %u run %u %u\n", m.seq, r.runId, r.reply);
                    fflush(report);
                }
            }
            sleepMs(periodMs);
        }
    }
done:
    printf("producer %d: sent %ld, accepted %ld, pending %ld, rejected %ld, no-run %ld, refused %ld\n",
           static_cast<int>(getpid()), sent, accepted, pending, rejected, noRun, refused);
    if (receipts)
        printf("producer %d: registrations %ld, stored %ld, not stored %ld, refused %ld\n",
               static_cast<int>(getpid()), gRegistrations, gStored, gNotStored, gRegRefused);
    return 0;
}
