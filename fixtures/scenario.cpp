// Scenario runner for the first loop: starts the supervisor as its child (so it is the
// trusted launcher), starts the scripted producer and the force fixture, injects one
// fault, and checks what the supervisor does by polling its status.
//
//   scenario [-b <bin-dir>] [-o <out-dir>] <name>|all|list
//
// Each scenario uses a fresh supervisor. Every check prints PASS or FAIL with the
// observed value; the exit status is 0 only if every check passed. The supervisor's
// ordered log for each scenario is written to <out-dir>/<name>.trace and .times, and each
// fixture's own record of what it sent to <out-dir>/<name>.<role>.<n>.sent, n counting the
// fixtures of that role in the order they were started (tests/check_senders.py).
// <out-dir>/<name>.requests is the launcher's own record of what it sent, one line per
// MsgSend written before the send (running number, message type, and role and pid for an
// authorize); <out-dir>/<name>.pids names the processes of the scenario. Both are read by
// tests/check_order.py, which compares the kernel traces of scenarios trace-order and
// trace-order-fail with the log.
// The emg-* scenarios run emg-resmgr alone, without a supervisor: each reader's record goes to
// <out-dir>/<name>.reader.<n>.hops (tests/check_emg_hops.py).
// The clf-* scenarios run the real pipeline: supervisor, hand-sim, emg-resmgr and the classifier.
// The classifier's send record is <name>.producer.<n>.sent, its windows record
// <name>.producer.<n>.windows (tests/check_classifier.py).
// The launch-* scenarios start `launcher`, which starts and owns that pipeline; the scenario is
// then not the supervisor's parent. The launcher's log is <name>.launcher. launch-orphan-cleanup
// runs two launchers one after the other; the first one's files are <name>-a.*, and
// <name>.children is the record of started children both are given (launcher -k).
// launch-sched reads policy, priority and run mask of every thread of the launcher and of its
// children from the kernel (/proc/<pid>/as) and compares them with common/sched.h.
// launch-types reads the security-policy type and the user id of the launcher and of everything
// it starts (the load and a respawned classifier included) from the kernel and compares them
// with the launcher's spawn lines and with docs/security.md.
// policy-denied starts `rogue` (fixtures/rogue.cpp) beside the launcher's pipeline with the
// classifier's type and user id and requires that it is refused a kill, a name, the connect to
// the launcher's control name and the rewind of /dev/emg, and may read /dev/emg; `rogue`'s
// lines are <name>.rogue. Which refusal is the kernel's and which is not: at policyDenied().
// launch-all-faults asks one launcher run for the plan's six faults with faultctl, in order:
// kill-classifier in the middle of a grip, freeze-classifier, flood, noise, flatline, rogue.
// The rogue is then started by the launcher; its lines are <name>.rogue.1.
// load-alone runs cpu-load (load/main.cpp) with nothing else: its two bounds. launch-starve is
// the classifier starvation: the same load below the classifier as the control, then above it
// through `faultctl flood`. starve-emg-a, -b and -c are measurement runs, started by name only
// (`make starve-emg`): they print one `starve-emg result` line each and are not part of `all`.
// starve-emg-trace is arm b with a kernel-trace capture (`make starve-trace`), by name only too.
// The sim-telemetry* scenarios are the TCP listener for hand-sim's telemetry (hand-sim -t) on
// the guest's own loopback address, and the one that reads, floods, closes or ignores it.
// receipts and source-failures are the two scenarios of this program's own supervisors that
// require source receipts (every other one it starts itself gets -u; the supervisors the launcher
// starts in the launch-* scenarios require them, with emg-resmgr as the source). In receipts the scripted producer
// registers windows and cites them (producer -R),
// named by this program as producer and as source at once. It shows the answers of the
// registration rule and of the admission rule to such a sender. It does not show that a
// source and a producer are independent processes, and a receipt never shows more than that
// a fresh window was available.
// source-failures is emg-resmgr -R with a supervisor that is absent, refuses, has no run, does
// not answer (SIGSTOP) or has ended: readers (emg_reader -i, ids in <name>.reader.<n>.hops.ids)
// keep getting hops with receipt id 0; a silent supervisor holds eight of nine readers, as built.
// launch-freeze-recover and launch-starve require that the command a classifier sends from the
// window it held through the freeze or the load is answered Expired and changes nothing.
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <devctl.h>
#include <pthread.h>
#include <sched.h>
#include <secpol/secpol.h>
#include <spawn.h>
#include <sys/dispatch.h>
#include <sys/ioctl.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/syspage.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/messages.h"
#include "../launcher/control.h"
#include "../launcher/lifecycle.h"
#include "../common/params.h"
#include "../common/sched.h"

using namespace steadyhand;
namespace p = steadyhand::params;

extern char** environ;

namespace {

enum Mode { kActive = 0, kHoldSafe = 1, kRelaxSafe = 2, kRecovering = 3 };
const char* const kModeNames[] = {"ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING"};
const char* const kRunNames[] = {"WAITING_FOR_FORCE", "RUNNING", "FAILED"};

std::string gBin = ".";
std::string gOut = ".";
std::string gScenario;  // set by startSupervisor, with the two counters
int gProducers = 0;
int gFixtures = 0;
int gCoid = -1;
int gFailures = 0;
std::vector<pid_t> gChildren;
std::string gPendingReport;     // report file of the fixture about to be started, for .pids
std::FILE* gRequests = nullptr; // <out>/<scenario>.requests
long gRequestNo = 0;
// Not -1 (source-failures): spawn() gives every child the write end as its stdout and stderr;
// a thread of this program passes what arrives on to stdout and keeps a copy (gCaptured).
int gCaptureFds[2] = {-1, -1};

std::uint64_t nowMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000ull + static_cast<std::uint64_t>(ts.tv_nsec) / 1000000ull;
}

void sleepMs(long ms) {
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, nullptr);
}

void check(bool ok, const char* what, const std::string& observed) {
    printf("scenario   %s  %s  [%s]\n", ok ? "PASS" : "FAIL", what, observed.c_str());
    if (!ok) ++gFailures;
}

std::string num(long v) { return std::to_string(v); }

pid_t spawn(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    const std::string path = gBin + "/" + args[0];
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (gCaptureFds[1] != -1) {
        posix_spawn_file_actions_adddup2(&fa, gCaptureFds[1], STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&fa, gCaptureFds[1], STDERR_FILENO);
        posix_spawn_file_actions_addclose(&fa, gCaptureFds[0]);
        posix_spawn_file_actions_addclose(&fa, gCaptureFds[1]);
        fflush(stdout);
    }
    const int rc = posix_spawn(&pid, path.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        fprintf(stderr, "scenario: cannot start %s: %s\n", path.c_str(), strerror(rc));
        exit(2);
    }
    gChildren.push_back(pid);
    // <program> <pid> <its report file, or ->
    if (std::FILE* f = fopen((gOut + "/" + gScenario + ".pids").c_str(), "a")) {
        const std::size_t slash = gPendingReport.rfind('/');
        fprintf(f, "%s %d %s\n", args[0].c_str(), static_cast<int>(pid),
                gPendingReport.empty() ? "-" : gPendingReport.substr(slash == std::string::npos ? 0 : slash + 1).c_str());
        fclose(f);
    }
    gPendingReport.clear();
    return pid;
}

void stopChild(pid_t pid) {
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    for (pid_t& c : gChildren)
        if (c == pid) c = -1;
}

// The launcher's record of its own sends. Buffered and written out in finish(): a write to
// the disk per status poll would disturb the timing of every scenario.
void noteRequest(std::uint16_t type, const char* role = nullptr, pid_t pid = 0) {
    if (gRequests == nullptr) return;
    ++gRequestNo;
    if (role != nullptr) fprintf(gRequests, "%ld 0x%04x %s %d\n", gRequestNo, type, role, static_cast<int>(pid));
    else fprintf(gRequests, "%ld 0x%04x\n", gRequestNo, type);
}

template <typename M>
void noteSend(const M& m) { noteRequest(m.type); }
void noteSend(const msg::Authorize& m) {
    noteRequest(m.type,
                m.role == msg::Role::Producer ? "producer" : m.role == msg::Role::Source ? "source" : "force", m.pid);
}

template <typename M>
bool request(const M& m, void* reply = nullptr, std::size_t size = 0) {
    noteSend(m);
    return MsgSend(gCoid, &m, sizeof m, reply, size) != -1;
}

msg::StatusReply status() {
    msg::Simple m{msg::kStatus, 0};
    msg::StatusReply r{};
    if (!request(m, &r, sizeof r)) {
        fprintf(stderr, "scenario: status request failed: %s\n", strerror(errno));
        exit(2);
    }
    return r;
}

void authorize(msg::Role role, pid_t pid) {
    msg::Authorize m{msg::kAuthorize, role, pid};
    if (!request(m)) {
        fprintf(stderr, "scenario: authorize failed: %s\n", strerror(errno));
        exit(2);
    }
}

// One event request, answered at once. A reply that says "throttled" is asked again after
// a short pause, so callers see only replies that read the ring.
msg::EventsReply readEvents(msg::EventCursor from, int coid = -1) {
    msg::EventsRequest m{msg::kEvents, 0, from};
    for (;;) {
        msg::EventsReply r{};
        noteSend(m);
        if (MsgSend(coid == -1 ? gCoid : coid, &m, sizeof m, &r, sizeof r) == -1) {
            fprintf(stderr, "scenario: event request failed: %s\n", strerror(errno));
            exit(2);
        }
        if ((r.flags & msg::kEventsThrottled) == 0) return r;
        sleepMs(2);
    }
}

std::string at(msg::EventCursor c) { return num(c.runId) + "/" + num(c.seq); }

// Everything held from `from` to the newest entry, one request after another.
struct Drained {
    std::vector<msg::EventEntry> events;
    msg::EventCursor next{0, 0};
    int requests = 0;
    bool lost = false;      // some reply carried kEventsLost
    bool inOrder = true;    // every entry follows the one before: seq + 1, or seq 1 of a later run
    bool tooMany = false;   // some reply had count > kEventBatchMax
};

void addBatch(Drained& d, const msg::EventsReply& r) {
    ++d.requests;
    if ((r.flags & msg::kEventsLost) != 0) d.lost = true;
    if (r.count > msg::kEventBatchMax) {
        d.tooMany = true;
        return;
    }
    for (std::uint32_t i = 0; i < r.count; ++i) {
        const msg::EventEntry& e = r.events[i];
        if (!d.events.empty()) {
            const msg::EventCursor prev = d.events.back().at;
            const bool follows = (e.at.runId == prev.runId && e.at.seq == prev.seq + 1) ||
                                 (e.at.runId > prev.runId && e.at.seq == 1);
            if (!follows) d.inOrder = false;
        }
        d.events.push_back(e);
    }
    d.next = r.next;
}

Drained drain(msg::EventCursor from, int coid = -1) {
    Drained d;
    d.next = from;
    for (;;) {
        const msg::EventsReply r = readEvents(d.next, coid);
        addBatch(d, r);
        if (d.tooMany || (r.flags & msg::kEventsMore) == 0) return d;
    }
}

long countKind(const Drained& d, msg::EventKind kind) {
    long n = 0;
    for (const msg::EventEntry& e : d.events)
        if (e.kind == kind) ++n;
    return n;
}

// Poll until the predicate holds. Returns the time it took, or -1 on timeout.
template <typename Pred>
long waitFor(long timeoutMs, Pred pred, msg::StatusReply* last = nullptr) {
    const std::uint64_t start = nowMs();
    for (;;) {
        const msg::StatusReply s = status();
        if (last != nullptr) *last = s;
        if (pred(s)) return static_cast<long>(nowMs() - start);
        if (nowMs() - start > static_cast<std::uint64_t>(timeoutMs)) return -1;
        sleepMs(2);
    }
}

void expectMode(const char* what, int mode, long timeoutMs) {
    msg::StatusReply s{};
    const long took = waitFor(
        timeoutMs, [mode](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.mode == mode; }, &s);
    check(took >= 0, what,
          took >= 0 ? std::string(kModeNames[mode]) + " after " + num(took) + " ms"
                    : std::string("still ") + kModeNames[s.mode] + ", run " +
                          kRunNames[static_cast<int>(s.run)]);
}

void expectRun(const char* what, msg::Run run, long timeoutMs) {
    msg::StatusReply s{};
    const long took = waitFor(timeoutMs, [run](const msg::StatusReply& r) { return r.run == run; }, &s);
    check(took >= 0, what,
          took >= 0 ? std::string(kRunNames[static_cast<int>(run)]) + " after " + num(took) + " ms"
                    : std::string("still ") + kRunNames[static_cast<int>(s.run)]);
}

// Watch for `ms`: true if the supervisor is never ACTIVE in that time.
bool neverActive(long ms, int* sawRecoveringOrigin = nullptr) {
    const std::uint64_t start = nowMs();
    while (nowMs() - start < static_cast<std::uint64_t>(ms)) {
        const msg::StatusReply s = status();
        if (s.mode == kActive) return false;
        if (s.mode == kRecovering && sawRecoveringOrigin != nullptr) *sawRecoveringOrigin = s.origin;
        sleepMs(2);
    }
    return true;
}

// Where the next fixture of this role writes its record of what it sent.
std::string reportFile(const char* role, int& count) {
    gPendingReport = gOut + "/" + gScenario + "." + role + "." + num(++count) + ".sent";
    return gPendingReport;
}

pid_t startSupervisor(const std::string& name, const std::vector<std::string>& extra = {},
                      bool receiptsRequired = false) {
    gScenario = name;
    gProducers = gFixtures = 0;
    gPendingReport.clear();
    if (std::FILE* f = fopen((gOut + "/" + name + ".pids").c_str(), "w")) {
        fprintf(f, "launcher %d -\n", static_cast<int>(getpid()));
        fclose(f);
    }
    gRequestNo = 0;
    gRequests = fopen((gOut + "/" + name + ".requests").c_str(), "w");
    if (gRequests != nullptr) setvbuf(gRequests, nullptr, _IOFBF, 1 << 16);
    // -u: the fixtures of these scenarios register no windows and cite no receipts, so the
    // supervisor is told not to require them. Receipt admission is not exercised there.
    // The scenario `receipts` alone leaves -u out.
    std::vector<std::string> args = {"supervisor", "-o", gOut + "/" + name};
    if (!receiptsRequired) args.insert(args.begin() + 1, "-u");
    args.insert(args.end(), extra.begin(), extra.end());
    const pid_t pid = spawn(args);
    gCoid = -1;
    for (int i = 0; i < 200 && gCoid == -1; ++i) {
        gCoid = name_open(msg::kSupervisorName, 0);
        if (gCoid == -1) sleepMs(10);
    }
    if (gCoid == -1) {
        fprintf(stderr, "scenario: supervisor did not attach its name\n");
        exit(2);
    }
    return pid;
}

pid_t startFixture(const std::vector<std::string>& extra = {}) {
    std::vector<std::string> args = {"force_fixture", "-r", reportFile("force", gFixtures)};
    args.insert(args.end(), extra.begin(), extra.end());
    const pid_t pid = spawn(args);
    authorize(msg::Role::ForceSource, pid);
    return pid;
}

// The simulated hand in place of the fixture: same role, same record naming.
pid_t startHandSim(const std::vector<std::string>& extra = {}) {
    std::vector<std::string> args = {"hand-sim", "-r", reportFile("force", gFixtures)};
    args.insert(args.end(), extra.begin(), extra.end());
    const pid_t pid = spawn(args);
    authorize(msg::Role::ForceSource, pid);
    return pid;
}

// Start a producer that waits `delayMs` before its first command, and make it the
// authorized session. The delay guarantees authorization lands before the first command.
pid_t startProducer(const std::string& segment, long delayMs = 60, const std::vector<std::string>& extra = {}) {
    std::vector<std::string> args = {"producer", "-d", num(delayMs), "-r", reportFile("producer", gProducers)};
    args.insert(args.end(), extra.begin(), extra.end());
    args.push_back(segment);
    const pid_t pid = spawn(args);
    authorize(msg::Role::Producer, pid);
    return pid;
}

void finish(pid_t supervisor) {
    // Stop the other processes first so none of them is mid-send when the channel goes.
    for (pid_t& c : gChildren) {
        if (c != -1 && c != supervisor) {
            kill(c, SIGKILL);
            waitpid(c, nullptr, 0);
        }
    }
    msg::Simple quit{msg::kQuit, 0};
    request(quit);
    if (gRequests != nullptr) {
        fclose(gRequests);
        gRequests = nullptr;
    }
    waitpid(supervisor, nullptr, 0);
    gChildren.clear();
    name_close(gCoid);
    sleepMs(50);
}

// Bring the system to ACTIVE with the hand open (gesture 1) or gripping (gesture 2).
pid_t reachActive(bool gripping) {
    startFixture();
    expectRun("run starts on the first fresh force reading", msg::Run::Running, 500);
    const pid_t producer = startProducer(gripping ? "2:0:20" : "1:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    if (gripping) {
        const long took = waitFor(2000, [](const msg::StatusReply& s) { return s.lastForce > p::holdThreshold; });
        check(took >= 0, "hand closes and force rises above the hold threshold", num(took) + " ms");
    }
    return producer;
}

// ---- scenarios ----------------------------------------------------------------------

void noInitialForce() {
    const pid_t sup = startSupervisor("no-initial-force");
    const pid_t producer = startProducer("1:10:20");
    waitpid(producer, nullptr, 0);
    const msg::StatusReply s = status();
    check(s.run == msg::Run::WaitingForForce && s.runId == 0, "no run without a force reading",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId));
    check(s.commandsNoRun == 10, "all 10 commands answered as no-run", num(s.commandsNoRun));
    finish(sup);
}

void killEmpty() {
    const pid_t sup = startSupervisor("kill-empty");
    const pid_t p1 = reachActive(false);
    printf("scenario   -- kill the producer (hand empty)\n");
    stopChild(p1);
    expectMode("fallback is RELAX_SAFE when not holding", kRelaxSafe, 300);

    printf("scenario   -- replacement producer sends one command too few\n");
    const pid_t p2 = startProducer("1:" + num(p::recoverN - 1) + ":20");
    int origin = -1;
    const bool stayedSafe = neverActive(400, &origin);
    waitpid(p2, nullptr, 0);
    msg::StatusReply s = status();
    check(stayedSafe && s.activations == 1, "one-short streak does not recover",
          std::string(kModeNames[s.mode]) + ", activations " + num(s.activations));
    check(origin == 1, "recovery kept the relax origin", "origin " + num(origin));

    printf("scenario   -- replacement producer sends a full streak\n");
    startProducer("1:0:20");
    expectMode("ACTIVE after a full recovery streak", kActive, 1000);
    s = status();
    check(s.activations == 2, "exactly one more activation", num(s.activations));
    finish(sup);
}

void hangHolding() {
    const pid_t sup = startSupervisor("hang-holding");
    const pid_t p1 = reachActive(true);
    printf("scenario   -- stop the producer with SIGSTOP (hand gripping)\n");
    kill(p1, SIGSTOP);
    expectMode("fallback is HOLD_SAFE when holding", kHoldSafe, 300);

    printf("scenario   -- replace the session, then let the old producer resume\n");
    const pid_t p2 = startProducer("2:0:20", 400);
    const std::uint32_t refusedBefore = status().unauthorized;
    kill(p1, SIGCONT);
    sleepMs(250);
    msg::StatusReply s = status();
    check(s.unauthorized > refusedBefore, "old session's commands are refused",
          num(s.unauthorized - refusedBefore) + " refused");
    check(s.mode == kHoldSafe && s.validStreak == 0, "refused commands earn no recovery credit",
          std::string(kModeNames[s.mode]) + ", streak " + num(s.validStreak));
    stopChild(p1);

    int origin = -1;
    const std::uint64_t start = nowMs();
    while (nowMs() - start < 1500) {
        s = status();
        if (s.mode == kRecovering) origin = s.origin;
        if (s.mode == kActive) break;
        sleepMs(2);
    }
    check(s.mode == kActive && s.activations == 2, "new session recovers to ACTIVE",
          std::string(kModeNames[s.mode]) + ", activations " + num(s.activations));
    check(origin == 0, "recovery kept the hold origin", "origin " + num(origin));
    (void)p2;
    finish(sup);
}

void holdTimeout() {
    const pid_t sup = startSupervisor("hold-timeout");
    const pid_t p1 = reachActive(true);
    printf("scenario   -- kill the producer, then a failed recovery attempt mid-hold\n");
    stopChild(p1);
    expectMode("fallback is HOLD_SAFE when holding", kHoldSafe, 300);
    const std::uint64_t holdStart = nowMs();

    sleepMs(2000);
    const std::uint32_t before = status().holdTicks;
    const pid_t p2 = startProducer("2:" + num(p::recoverN - 1) + ":20");
    waitpid(p2, nullptr, 0);
    sleepMs(150);
    msg::StatusReply s = status();
    check(s.mode == kHoldSafe && s.holdTicks > before, "hold timer keeps running across the failed recovery",
          "hold ticks " + num(before) + " -> " + num(s.holdTicks));

    const long took = waitFor(5000, [](const msg::StatusReply& r) { return r.mode == kRelaxSafe; });
    const long total = static_cast<long>(nowMs() - holdStart);
    const long expected = static_cast<long>(p::holdTimeout) * p::tickMs;
    check(took >= 0 && total >= expected && total <= expected + 300,
          "hold times out to RELAX_SAFE on schedule, not restarted by the attempt",
          num(total) + " ms after hold entry, limit " + num(expected) + " ms");
    finish(sup);
}

void forceLoss(bool gripping) {
    const pid_t sup = startSupervisor(gripping ? "force-loss-gripping" : "force-loss-empty");
    const pid_t fixture = startFixture();
    expectRun("run starts on the first fresh force reading", msg::Run::Running, 500);
    startProducer(gripping ? "2:0:20" : "1:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    if (gripping) {
        const long took = waitFor(2000, [](const msg::StatusReply& s) { return s.lastForce > p::holdThreshold; });
        check(took >= 0, "hand closes and force rises above the hold threshold", num(took) + " ms");
    }

    printf("scenario   -- stop the force fixture with SIGSTOP\n");
    kill(fixture, SIGSTOP);
    expectRun("stale force latches FAILED", msg::Run::Failed, 400);
    msg::StatusReply s = status();
    check(s.failReason == msg::FailReason::ForceStale, "reason recorded as stale force",
          "reason " + num(static_cast<int>(s.failReason)));

    printf("scenario   -- force feedback returns\n");
    kill(fixture, SIGCONT);
    sleepMs(300);
    s = status();
    check(s.run == msg::Run::Failed && s.runId == 1, "returning feedback does not resume the run",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId));
    const std::uint32_t noRunBefore = s.commandsNoRun;
    sleepMs(100);
    check(status().commandsNoRun > noRunBefore, "commands are disabled while FAILED",
          num(status().commandsNoRun - noRunBefore) + " answered as no-run");

    printf("scenario   -- explicit restart\n");
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    const long took = waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; });
    check(took >= 0, "restart plus a fresh force reading starts run 2", num(took) + " ms");
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);
    finish(sup);
}

// Restart while the hand still grips. The fixture's force stays high until it resets, so
// the first sample after the restart is a gripping one carrying the old echo. It must be
// answered "waiting"; run 2 starts only on the sample taken after the reset.
void restartGripping() {
    const pid_t sup = startSupervisor("restart-gripping");
    const pid_t fixture = startFixture({"-s"});
    expectRun("run 1 starts once the fixture echoes pending run 1", msg::Run::Running, 500);
    msg::StatusReply s = status();
    check(s.runId == 1 && s.forceWaiting >= 1 && s.lastWaitingEcho == 0,
          "power-on: a sample without the echo was answered waiting first",
          "run id " + num(s.runId) + ", " + num(s.forceWaiting) + " waiting, echo " + num(s.lastWaitingEcho));
    const pid_t p1 = startProducer("2:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    long took = waitFor(2000, [](const msg::StatusReply& r) { return r.lastForce > p::holdThreshold; });
    check(took >= 0, "hand closes and force rises above the hold threshold", num(took) + " ms");

    printf("scenario   -- stop the force fixture with SIGSTOP, then the producer\n");
    kill(fixture, SIGSTOP);
    expectRun("stale force latches FAILED", msg::Run::Failed, 400);
    stopChild(p1);  // nothing moves the hand at the start of run 2

    printf("scenario   -- force feedback returns, still gripping\n");
    kill(fixture, SIGCONT);
    sleepMs(200);
    s = status();
    check(s.run == msg::Run::Failed && s.runId == 1 && s.pendingRunId == 0,
          "returning feedback does not resume the run; no run pending while FAILED",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId) + ", pending " +
              num(s.pendingRunId));

    printf("scenario   -- explicit restart\n");
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    s = status();  // a force sample may already have been handled since the restart
    check(s.run == msg::Run::WaitingForForce && s.pendingRunId == 2,
          "restart announces pending run 2 and waits",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", pending " + num(s.pendingRunId));
    took = waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; }, &s);
    check(took >= 0, "run 2 starts after the fixture resets and echoes", num(took) + " ms");
    check(s.forceWaiting >= 1 && s.lastWaitingForce > p::holdThreshold && s.lastWaitingEcho == 1,
          "the gripping sample with the old echo was answered waiting and did not start run 2",
          num(s.forceWaiting) + " waiting, last value " + num(s.lastWaitingForce) + ", echo " +
              num(s.lastWaitingEcho));
    check(s.lastForce == 0, "run 2 starts on the reset force reading", "lastForce " + num(s.lastForce));
    check(s.target == 0 && s.thumb == 0 && s.fingers[0] == 0 && s.fingers[1] == 0 && s.fingers[2] == 0 &&
              s.fingers[3] == 0 && s.startup == 1,
          "run 2 starts with all targets at rest",
          "target " + num(s.target) + ", joints " + num(s.thumb) + " " + num(s.fingers[0]) + " " +
              num(s.fingers[1]) + " " + num(s.fingers[2]) + " " + num(s.fingers[3]));

    printf("scenario   -- a producer sends two commands, then a full streak\n");
    const pid_t p2 = startProducer("1:2:20");
    waitpid(p2, nullptr, 0);
    sleepMs(50);
    s = status();
    check(s.run == msg::Run::Running && s.mode != kActive && s.activations == 0,
          "two commands do not finish the power-on streak of run 2",
          std::string(kModeNames[s.mode]) + ", activations " + num(s.activations));
    startProducer("1:0:20");
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);
    finish(sup);
}

void badForce(const char* name, const char* flag, msg::FailReason reason, const char* what) {
    const pid_t sup = startSupervisor(name);
    startFixture({flag, "60"});
    expectRun("run starts on the first fresh force reading", msg::Run::Running, 500);
    startProducer("1:0:20");
    expectRun(what, msg::Run::Failed, 1500);
    const msg::StatusReply s = status();
    check(s.failReason == reason, "reason recorded", "reason " + num(static_cast<int>(s.failReason)));
    sleepMs(200);
    check(status().run == msg::Run::Failed, "later good samples do not clear the latch",
          kRunNames[static_cast<int>(status().run)]);
    finish(sup);
}

void unauthorized() {
    const pid_t sup = startSupervisor("unauthorized");
    reachActive(false);
    printf("scenario   -- a second, unauthorized producer sends commands\n");
    const msg::StatusReply before = status();
    const pid_t rogue = spawn({"producer", "-x", "20", "-r", reportFile("producer", gProducers), "2:0:5"});
    waitpid(rogue, nullptr, 0);
    const msg::StatusReply s = status();
    check(s.unauthorized - before.unauthorized == 20, "all 20 rogue commands refused",
          num(s.unauthorized - before.unauthorized));
    check(s.mode == kActive && s.target == 1, "rogue commands changed nothing",
          std::string(kModeNames[s.mode]) + ", target " + num(s.target));
    check(s.receivePriority == 40, "receive loop stays at its own priority", num(s.receivePriority));
    finish(sup);
}

// The two producer-loss cases not covered above: killed while gripping, hung while empty.
void lossOther(bool gripping) {
    const pid_t sup = startSupervisor(gripping ? "kill-holding" : "hang-empty");
    const pid_t p1 = reachActive(gripping);
    if (gripping) {
        printf("scenario   -- kill the producer (hand gripping)\n");
        stopChild(p1);
        expectMode("fallback is HOLD_SAFE when holding", kHoldSafe, 300);
    } else {
        printf("scenario   -- stop the producer with SIGSTOP (hand empty)\n");
        kill(p1, SIGSTOP);
        expectMode("fallback is RELAX_SAFE when not holding", kRelaxSafe, 300);
    }
    finish(sup);
}

// Two command spacings around the deadline. Just under it, a command often arrives with the
// age already at the limit and no timeout follows (command first). Well over it, the
// deadline tick always comes first and the hand falls back. One spacing just over the
// deadline was tried first and failed: it locked in step with the recovery streak, so the
// hand was never ACTIVE for two commands in a row. The assertions on the order are made
// from the log, by tests/check_boundary.py.
void deadlineBoundary() {
    const pid_t sup = startSupervisor("deadline-boundary");
    startFixture();
    expectRun("run starts on the first fresh force reading", msg::Run::Running, 500);
    const long deadlineMs = static_cast<long>(p::deadlineTicks) * p::tickMs;
    const pid_t producer =
        startProducer("1:10:" + num(deadlineMs + 15), 60, {"1:20:20", "1:40:" + num(deadlineMs - 5)});
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    waitpid(producer, nullptr, 0);
    const msg::StatusReply s = status();
    check(s.activations >= 1, "run completed", "activations " + num(s.activations));
    finish(sup);
}

// A step log far too small for the run. Control must not notice: the supervisor keeps
// stepping, falls back when the producer dies and recovers with a new one, all after the
// log filled. The log itself must end in INCOMPLETE and be rejected by the trace checker;
// qnx/run-scenarios.sh checks that, with the same capacity.
void logFull() {
    const long capacity = 200;
    const pid_t sup = startSupervisor("log-full", {"-n", num(capacity)});
    const pid_t p1 = reachActive(false);
    // Ticks alone are one input per tickMs; three times the capacity in ticks is well past it.
    sleepMs(3 * capacity * p::tickMs);
    msg::StatusReply s = status();
    check(s.run == msg::Run::Running && s.mode == kActive, "still ACTIVE long after the step log filled",
          std::string(kModeNames[s.mode]) + ", run " + kRunNames[static_cast<int>(s.run)]);

    printf("scenario   -- kill the producer, then start a replacement\n");
    stopChild(p1);
    expectMode("ticks are still stepped: fallback is RELAX_SAFE", kRelaxSafe, 300);
    startProducer("1:0:20");
    expectMode("commands are still answered: ACTIVE after a full recovery streak", kActive, 1000);
    s = status();
    check(s.activations == 2, "exactly one more activation", num(s.activations));
    finish(sup);
}

// ACTIVE with the hand open and the first target taken, so that the run makes no further
// events of its own and the scenarios below can count the ones they cause.
void reachQuietActive() {
    reachActive(false);
    const long took = waitFor(1000, [](const msg::StatusReply& s) { return s.target == 1; });
    check(took >= 0, "the first target is taken; the run is quiet from here", num(took) + " ms");
}

// A process nobody authorized sends commands until `n` were refused: n Refused events and
// nothing else. Returns its pid after it has exited.
pid_t refusedCommands(long n) {
    const pid_t rogue = spawn({"producer", "-x", num(n), "-r", reportFile("producer", gProducers), "2:0:5"});
    waitpid(rogue, nullptr, 0);
    return rogue;
}

// A reader that stops for a while and one that goes away mid-drain. Neither loses an
// event while fewer than the ring's capacity arrive, and neither disturbs the run.
void eventsSlowReader() {
    const pid_t sup = startSupervisor("events-slow-reader");
    reachQuietActive();
    Drained d = drain({0, 0});
    check(!d.events.empty() && d.events[0].kind == msg::EventKind::RunStarted && d.events[0].at.runId == 1 &&
              d.events[0].at.seq == 1 && d.inOrder && !d.lost,
          "the run's events so far, read to the end, begin with RunStarted at 1/1",
          num(static_cast<long>(d.events.size())) + " events, next " + at(d.next));
    const msg::EventCursor saved = d.next;

    printf("scenario   -- the reader stops; 40 commands are refused meanwhile\n");
    const long n = 40;
    pid_t rogue = refusedCommands(n);
    d = drain(saved);
    bool allRefusals = static_cast<long>(d.events.size()) == n;
    for (const msg::EventEntry& e : d.events)
        if (e.kind != msg::EventKind::Refused || e.code != msg::kCommand || e.a != static_cast<std::uint32_t>(rogue))
            allRefusals = false;
    check(allRefusals && d.inOrder && !d.events.empty() && d.events[0].at.seq == saved.seq,
          "the drain returns every refusal once, in order, from the saved cursor",
          num(static_cast<long>(d.events.size())) + " events, first " +
              (d.events.empty() ? "-" : at(d.events[0].at)) + ", next " + at(d.next));
    check(!d.lost && d.requests > 1, "nothing lost, and more than one request was needed",
          num(d.requests) + " requests, lost flag " + num(d.lost));

    printf("scenario   -- a second connection reads one batch and closes; the first continues\n");
    const msg::EventCursor saved2 = d.next;
    rogue = refusedCommands(n);
    const int other = name_open(msg::kSupervisorName, 0);
    const msg::EventsReply first = readEvents(saved2, other);
    name_close(other);
    check(other != -1 && first.count == msg::kEventBatchMax && (first.flags & msg::kEventsMore) != 0,
          "the second connection got a full batch with more to come, then closed",
          num(first.count) + " events, flags " + num(first.flags));
    Drained rest;
    addBatch(rest, first);
    for (msg::EventsReply r = first; (r.flags & msg::kEventsMore) != 0;) {
        r = readEvents(rest.next);
        addBatch(rest, r);
    }
    check(static_cast<long>(rest.events.size()) == n && rest.inOrder && !rest.lost && !rest.tooMany &&
              rest.events[0].at.seq == saved2.seq,
          "the first connection continues from the saved cursor: nothing lost or repeated",
          num(static_cast<long>(rest.events.size())) + " events over " + num(rest.requests) + " requests");
    const msg::StatusReply s = status();
    check(s.run == msg::Run::Running && s.mode == kActive && s.activations == 1,
          "the supervisor is still RUNNING and ACTIVE",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", " + kModeNames[s.mode]);
    finish(sup);
}

// A ring of 32 entries and 50 events nobody read: the reader is told exactly which it lost.
void eventsOverflow() {
    const pid_t sup = startSupervisor("events-overflow", {"-e", "32"});
    reachQuietActive();
    Drained d = drain({0, 0});
    const msg::EventCursor saved = d.next;
    check(!d.lost && d.inOrder && !d.events.empty(), "read to the end before the overflow",
          num(static_cast<long>(d.events.size())) + " events, next " + at(saved));

    printf("scenario   -- 50 commands are refused while nobody reads\n");
    refusedCommands(50);
    const msg::EventsReply r = readEvents(saved);
    const bool lost = (r.flags & msg::kEventsLost) != 0;
    check(lost && r.lostFirst.runId == saved.runId && r.lostFirst.seq == saved.seq,
          "the next read says events were lost, starting at the reader's cursor",
          "flags " + num(r.flags) + ", lost " + at(r.lostFirst) + " to " + at(r.lostLast));
    check(lost && r.count > 0 && r.lostLast.runId == r.events[0].at.runId &&
              r.lostLast.seq + 1 == r.events[0].at.seq && r.events[0].at.seq == r.oldest.seq,
          "the lost range ends right before the first event returned, the oldest held",
          "first returned " + (r.count > 0 ? at(r.events[0].at) : std::string("-")) + ", oldest " + at(r.oldest));
    d = Drained{};
    addBatch(d, r);
    for (msg::EventsReply more = r; (more.flags & msg::kEventsMore) != 0;) {
        more = readEvents(d.next);
        addBatch(d, more);
    }
    const long lostCount = static_cast<long>(r.lostLast.seq) - saved.seq + 1;
    const long got = static_cast<long>(d.events.size());
    check(d.inOrder && got == 32 && d.requests == 2 && lostCount + got == 50,
          "the rest follows in order, without a second loss marker: lost plus read is all 50",
          num(lostCount) + " lost, " + num(got) + " read in " + num(d.requests) + " requests");
    check(d.requests == 2 && countKind(d, msg::EventKind::Refused) == got, "only the first reply carried the loss",
          num(countKind(d, msg::EventKind::Refused)) + " refusals read");
    const msg::StatusReply s = status();
    check(s.run == msg::Run::Running && s.mode == kActive, "the supervisor is still RUNNING and ACTIVE",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", " + kModeNames[s.mode]);
    finish(sup);
}

// Reading across a failed run and a restart, with a cursor that still points into run 1.
void eventsOldRun() {
    const pid_t sup = startSupervisor("events-old-run", {"-e", "32"});
    const pid_t fixture = startFixture();
    expectRun("run starts on the first fresh force reading", msg::Run::Running, 500);
    startProducer("1:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    Drained d = drain({0, 0});
    check(!d.events.empty() && d.inOrder && d.next.runId == 1, "run 1 read to the end",
          num(static_cast<long>(d.events.size())) + " events, next " + at(d.next));

    printf("scenario   -- stop the force fixture with SIGSTOP; drain while FAILED\n");
    kill(fixture, SIGSTOP);
    expectRun("stale force latches FAILED", msg::Run::Failed, 400);
    d = drain(d.next);
    bool sawFailed = false;
    for (const msg::EventEntry& e : d.events)
        if (e.kind == msg::EventKind::RunFailed && e.at.runId == 1 &&
            e.code == static_cast<std::uint16_t>(msg::FailReason::ForceStale))
            sawFailed = true;
    check(sawFailed && d.inOrder && !d.lost, "the drain while FAILED returns RunFailed with the reason",
          num(static_cast<long>(d.events.size())) + " events, next " + at(d.next));
    msg::StatusReply s = status();
    const std::uint32_t noRunBefore = s.commandsNoRun;
    sleepMs(100);
    const msg::EventsReply again = readEvents(d.next);
    s = status();
    check(s.run == msg::Run::Failed && s.runId == 1 && again.run == msg::Run::Failed && again.count == 0 &&
              s.commandsNoRun > noRunBefore,
          "reading changed nothing: still FAILED, commands still answered no-run",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", " + num(s.commandsNoRun - noRunBefore) +
              " answered as no-run");
    const msg::EventCursor run1 = d.next;  // one past the newest run-1 entry so far

    printf("scenario   -- force feedback returns, explicit restart, run 2\n");
    kill(fixture, SIGCONT);
    sleepMs(100);
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    const long took = waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; });
    check(took >= 0, "restart plus a fresh force reading starts run 2", num(took) + " ms");
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);
    d = drain(run1);
    std::size_t firstRun2 = 0;
    while (firstRun2 < d.events.size() && d.events[firstRun2].at.runId == 1) ++firstRun2;
    check(firstRun2 >= 1 && d.events[0].at.seq == run1.seq && d.events[0].kind == msg::EventKind::RestartRequested &&
              d.events[0].code == static_cast<std::uint16_t>(msg::Run::Failed) && d.events[0].a == 2,
          "the run-1 cursor first gets the rest of run 1: the restart request",
          num(static_cast<long>(firstRun2)) + " run-1 events");
    check(firstRun2 < d.events.size() && d.events[firstRun2].at.runId == 2 && d.events[firstRun2].at.seq == 1 &&
              d.events[firstRun2].kind == msg::EventKind::RunStarted && d.inOrder && !d.lost && d.next.runId == 2,
          "then run 2 from sequence number 1, beginning with RunStarted, nothing lost",
          num(static_cast<long>(d.events.size() - firstRun2)) + " run-2 events, next " + at(d.next));

    printf("scenario   -- 40 refused commands overwrite the rest of run 1; the run-1 cursor again\n");
    refusedCommands(40);
    const msg::EventsReply r = readEvents(run1);
    check((r.flags & msg::kEventsLost) != 0 && r.lostFirst.runId == 1 && r.lostFirst.seq == run1.seq &&
              r.lostLast.runId == 2,
          "loss is reported from the run-1 cursor into run 2",
          "flags " + num(r.flags) + ", lost " + at(r.lostFirst) + " to " + at(r.lostLast));
    check(r.count > 0 && r.events[0].at.runId == 2 && r.events[0].at.seq == r.lostLast.seq + 1,
          "the first event returned follows the lost range", r.count > 0 ? at(r.events[0].at) : std::string("-"));
    s = status();
    check(s.run == msg::Run::Running && s.runId == 2 && s.mode == kActive, "run 2 is still RUNNING and ACTIVE",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", " + kModeNames[s.mode]);
    finish(sup);
}

// Two threads ask for events as fast as the supervisor answers, each on its own
// connection, always from the oldest entry so that every admitted request copies a full batch.
struct Flood {
    std::uint64_t untilMs = 0;
    long sent = 0, throttled = 0, full = 0, failed = 0;
    std::uint32_t maxCount = 0;
};

void* floodThread(void* arg) {
    Flood& f = *static_cast<Flood*>(arg);
    const int coid = name_open(msg::kSupervisorName, 0);
    if (coid == -1) {
        f.failed = 1;
        return nullptr;
    }
    const msg::EventsRequest m{msg::kEvents, 0, {0, 0}};
    while (nowMs() < f.untilMs) {
        msg::EventsReply r{};
        if (MsgSend(coid, &m, sizeof m, &r, sizeof r) == -1) {
            ++f.failed;
            continue;
        }
        ++f.sent;
        if ((r.flags & msg::kEventsThrottled) != 0) ++f.throttled;
        if (r.count == msg::kEventBatchMax) ++f.full;
        if (r.count > f.maxCount) f.maxCount = r.count;
    }
    name_close(coid);
    return nullptr;
}

void eventsFlood() {
    const pid_t sup = startSupervisor("events-flood");
    reachActive(true);
    refusedCommands(20);  // so that the ring holds more than one batch
    const msg::StatusReply before = status();
    const msg::EventsReply held = readEvents({0, 0});
    check(before.mode == kActive && held.count == msg::kEventBatchMax, "ACTIVE and gripping, a full batch is held",
          std::string(kModeNames[before.mode]) + ", batch of " + num(held.count));

    printf("scenario   -- two threads send event requests back to back for 2 s\n");
    const long floodMs = 2000;
    Flood flood[2];
    pthread_t threads[2];
    for (int i = 0; i < 2; ++i) {
        flood[i].untilMs = nowMs() + floodMs;
        if (pthread_create(&threads[i], nullptr, floodThread, &flood[i]) != 0) {
            fprintf(stderr, "scenario: cannot start a flood thread\n");
            exit(2);
        }
    }
    long polls = 0, notActive = 0;
    const std::uint64_t until = nowMs() + floodMs;
    while (nowMs() < until) {
        const msg::StatusReply s = status();
        ++polls;
        if (s.run != msg::Run::Running || s.mode != kActive) ++notActive;
        sleepMs(2);
    }
    for (pthread_t& t : threads) pthread_join(t, nullptr);

    const long sent = flood[0].sent + flood[1].sent;
    const long throttled = flood[0].throttled + flood[1].throttled;
    const long full = flood[0].full + flood[1].full;
    const long failed = flood[0].failed + flood[1].failed;
    const std::uint32_t maxCount = flood[0].maxCount > flood[1].maxCount ? flood[0].maxCount : flood[1].maxCount;
    const msg::StatusReply s = status();
    check(sent > 1000 && failed == 0, "the flood ran and every request was answered",
          num(sent) + " requests in " + num(floodMs) + " ms, " + num(failed) + " failed");
    check(notActive == 0 && s.run == msg::Run::Running && s.mode == kActive,
          "the supervisor stayed ACTIVE throughout", num(notActive) + " of " + num(polls) + " polls not ACTIVE");
    check(s.activations == before.activations && s.runId == before.runId, "no fallback and recovery happened",
          "activations " + num(before.activations) + " -> " + num(s.activations));
    check(throttled > 0 && full > 0, "some requests were throttled, the others copied a batch",
          num(throttled) + " throttled, " + num(full) + " full batches");
    check(maxCount <= msg::kEventBatchMax, "no reply carried more than one batch", "largest count " + num(maxCount));
    finish(sup);
}

// The scenarios captured with the kernel tracer (docs/trace.md). A capture runs from
// before the supervisor starts until after it has exited, so it holds both marker requests:
// the first status request, sent before any fixture exists, and the quit request. In
// trace-order: no force failure and no malformed command; tests/check_order.py derives "the
// run is Running" from the senders' records and the kernel order alone.
pid_t startKernelTrace(const std::string& file) {
    const char* const argv[] = {"tracelogger", "-w", "-n", "0", "-f", file.c_str(), nullptr};
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, "tracelogger", nullptr, nullptr, const_cast<char* const*>(argv), environ);
    if (rc != 0) {
        fprintf(stderr, "scenario: cannot start tracelogger: %s\n", strerror(rc));
        exit(2);
    }
    // The file appears before tracing is switched on; give it a moment more. Should the
    // first marker be missed all the same, the order check fails on the missing marker.
    for (int i = 0; i < 200 && access(file.c_str(), F_OK) != 0; ++i) sleepMs(10);
    sleepMs(300);
    return pid;
}

void stopKernelTrace(pid_t tracer) {
    sleepMs(100);
    kill(tracer, SIGTERM);
    int st = 0;
    waitpid(tracer, &st, 0);
    check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "tracelogger stopped and wrote the capture",
          WIFEXITED(st) ? "exit " + num(WEXITSTATUS(st)) : std::string("killed by a signal"));
}

void traceOrder() {
    const pid_t tracer = startKernelTrace(gOut + "/trace-order.kev");
    const pid_t sup = startSupervisor("trace-order");
    msg::StatusReply s = status();  // marker 1
    check(s.run == msg::Run::WaitingForForce && s.runId == 0, "marker: first status request, before any run",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId));

    startFixture();
    expectRun("run 1 starts on the first fresh force reading", msg::Run::Running, 500);
    const pid_t p1 = startProducer("1:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);

    printf("scenario   -- an unauthorized producer sends 5 commands; one event request\n");
    const std::uint32_t refusedBefore = status().unauthorized;
    refusedCommands(5);
    const msg::EventsReply ev = readEvents({0, 0});
    s = status();
    check(s.unauthorized - refusedBefore == 5 && ev.count > 0, "5 commands refused, events readable",
          num(s.unauthorized - refusedBefore) + " refused, " + num(ev.count) + " events");

    printf("scenario   -- restart while RUNNING\n");
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    const long took = waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; });
    check(took >= 0, "run 2 starts after the fixture echoes", num(took) + " ms");
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);

    printf("scenario   -- a second producer is authorized while RUNNING\n");
    const std::uint32_t before = status().unauthorized;
    startProducer("1:0:20");
    sleepMs(150);
    s = status();
    check(s.unauthorized > before, "the first producer's commands are now refused",
          num(s.unauthorized - before) + " refused");
    stopChild(p1);
    expectMode("ACTIVE with the second producer", kActive, 1000);
    sleepMs(100);
    finish(sup);  // marker 2: the quit request
    stopKernelTrace(tracer);
}

// The second captured scenario: a run that fails on a tick inside the window. The force
// fixture is stopped and stays stopped, the supervisor fails the run for stale force on a
// tick, and the producer's commands keep arriving. Nothing else happens in this capture: no
// restart, no second producer, no refused sender. The producer's period is 5 ms, half the
// tick, so that normally one tick at most lies between two commands: tests/check_order.py
// names the failing tick only when exactly one tick pulse lies between the last message
// answered `run` and the first command answered `norun`.
void traceOrderFail() {
    const pid_t tracer = startKernelTrace(gOut + "/trace-order-fail.kev");
    const pid_t sup = startSupervisor("trace-order-fail");
    msg::StatusReply s = status();  // marker 1
    check(s.run == msg::Run::WaitingForForce && s.runId == 0, "marker: first status request, before any run",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId));

    const pid_t fixture = startFixture();
    expectRun("run 1 starts on the first fresh force reading", msg::Run::Running, 500);
    startProducer("1:0:5");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);

    printf("scenario   -- stop the force fixture with SIGSTOP and leave it stopped\n");
    kill(fixture, SIGSTOP);
    expectRun("stale force latches FAILED", msg::Run::Failed, 400);
    s = status();
    check(s.failReason == msg::FailReason::ForceStale && s.runId == 1, "reason recorded as stale force, run 1",
          "reason " + num(static_cast<int>(s.failReason)) + ", run id " + num(s.runId));
    const std::uint32_t noRunBefore = s.commandsNoRun;
    sleepMs(100);
    s = status();
    check(s.commandsNoRun > noRunBefore && s.run == msg::Run::Failed && s.runId == 1,
          "commands keep arriving and are answered as no-run; still FAILED",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", " + num(s.commandsNoRun - noRunBefore) +
              " answered as no-run");
    finish(sup);  // marker 2: the quit request
    stopKernelTrace(tracer);
}

// ---- the same flows with hand-sim as the force source --------------------------------

std::string joints(const msg::StatusReply& s) {
    return num(s.thumb) + " " + num(s.fingers[0]) + " " + num(s.fingers[1]) + " " + num(s.fingers[2]) + " " +
           num(s.fingers[3]);
}

// Grip an object and let it go; then an empty hand closes fully and reads no force.
void simGrip() {
    const pid_t sup = startSupervisor("sim-grip");
    const pid_t sim = startHandSim();
    expectRun("run starts once hand-sim echoes pending run 1", msg::Run::Running, 500);
    const pid_t p1 = startProducer("1:0:20", 60, {"2:100:20"});  // grip for 2 s, then open
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    msg::StatusReply s{};
    long took = waitFor(2000, [](const msg::StatusReply& r) { return r.lastForce > p::holdThreshold; }, &s);
    check(took >= 0, "hand closes on the object and force rises above the hold threshold",
          num(took) + " ms, force " + num(s.lastForce));
    took = waitFor(4000, [](const msg::StatusReply& r) { return r.target == 1 && r.lastForce == 0; }, &s);
    check(took >= 0 && s.run == msg::Run::Running && s.mode == kActive, "hand opens and the force goes back to 0",
          num(took) + " ms, target " + num(s.target) + ", force " + num(s.lastForce));

    printf("scenario   -- replace hand-sim with one that has no object; restart\n");
    stopChild(p1);
    stopChild(sim);
    expectRun("run 1 ends FAILED when its force source is gone", msg::Run::Failed, 400);
    startHandSim({"-o", "none"});
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    took = waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; });
    check(took >= 0, "run 2 starts on the empty hand", num(took) + " ms");
    startProducer("2:0:20");
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);
    std::uint32_t largest = 0;
    long polls = 0;
    took = waitFor(
        3000,
        [&](const msg::StatusReply& r) {
            ++polls;
            if (r.lastForce > largest) largest = r.lastForce;
            return r.thumb == 900 && r.fingers[0] == 900 && r.fingers[1] == 900 && r.fingers[2] == 900 &&
                   r.fingers[3] == 900;
        },
        &s);
    check(took >= 0, "the gripping gesture closes the commanded joints fully", num(took) + " ms, joints " + joints(s));
    sleepMs(300);  // time for the plant to follow
    s = status();
    if (s.lastForce > largest) largest = s.lastForce;
    check(largest == 0 && s.run == msg::Run::Running && s.mode == kActive,
          "the empty hand reads force 0 at every pose on the way and when closed",
          "largest force " + num(largest) + " over " + num(polls + 1) + " polls");
    finish(sup);
}

// forceLoss() with hand-sim. Empty: no object and the hand open.
void simForceLoss(bool gripping) {
    const pid_t sup = startSupervisor(gripping ? "sim-force-loss-gripping" : "sim-force-loss-empty");
    const pid_t sim = gripping ? startHandSim() : startHandSim({"-o", "none"});
    expectRun("run starts once hand-sim echoes pending run 1", msg::Run::Running, 500);
    startProducer(gripping ? "2:0:20" : "1:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    msg::StatusReply s{};
    if (gripping) {
        const long took = waitFor(2000, [](const msg::StatusReply& r) { return r.lastForce > p::holdThreshold; }, &s);
        check(took >= 0, "hand closes on the object and force rises above the hold threshold",
              num(took) + " ms, force " + num(s.lastForce));
    } else {
        const long took = waitFor(1000, [](const msg::StatusReply& r) { return r.target == 1; }, &s);
        check(took >= 0 && s.lastForce == 0, "hand open and empty, force 0", "force " + num(s.lastForce));
    }

    printf("scenario   -- stop hand-sim with SIGSTOP\n");
    kill(sim, SIGSTOP);
    expectRun("stale force latches FAILED", msg::Run::Failed, 400);
    s = status();
    check(s.failReason == msg::FailReason::ForceStale, "reason recorded as stale force",
          "reason " + num(static_cast<int>(s.failReason)));

    printf("scenario   -- force feedback returns\n");
    kill(sim, SIGCONT);
    sleepMs(300);
    s = status();
    check(s.run == msg::Run::Failed && s.runId == 1 && s.pendingRunId == 0,
          "returning feedback does not resume the run",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId));
    const std::uint32_t noRunBefore = s.commandsNoRun;
    sleepMs(100);
    check(status().commandsNoRun > noRunBefore, "commands are disabled while FAILED",
          num(status().commandsNoRun - noRunBefore) + " answered as no-run");

    printf("scenario   -- explicit restart\n");
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    const long took =
        waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; }, &s);
    check(took >= 0, "restart plus a fresh force reading after the reset starts run 2", num(took) + " ms");
    check(s.lastForce == 0, "run 2 starts on the reset force reading", "lastForce " + num(s.lastForce));
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);
    finish(sup);
}

// The force source dies while the hand grips. A new process alone resumes nothing; after an
// explicit restart, run 2 starts only once the new process has echoed the pending id.
void simConsumerLoss() {
    const pid_t sup = startSupervisor("sim-consumer-loss");
    const pid_t sim = startHandSim();
    expectRun("run starts once hand-sim echoes pending run 1", msg::Run::Running, 500);
    startProducer("2:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    msg::StatusReply s{};
    long took = waitFor(2000, [](const msg::StatusReply& r) { return r.lastForce > p::holdThreshold; }, &s);
    check(took >= 0, "hand closes on the object and force rises above the hold threshold",
          num(took) + " ms, force " + num(s.lastForce));

    printf("scenario   -- kill hand-sim (hand gripping)\n");
    stopChild(sim);
    expectRun("loss of the force source latches FAILED", msg::Run::Failed, 400);
    s = status();
    check(s.failReason == msg::FailReason::ForceStale, "reason recorded as stale force",
          "reason " + num(static_cast<int>(s.failReason)));

    printf("scenario   -- a new hand-sim is started and authorized\n");
    startHandSim();
    sleepMs(300);
    s = status();
    check(s.run == msg::Run::Failed && s.runId == 1 && s.pendingRunId == 0,
          "a new force source does not resume the run",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId));

    printf("scenario   -- explicit restart\n");
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    s = status();  // a force sample may already have been handled since the restart
    check(s.run == msg::Run::WaitingForForce && s.pendingRunId == 2,
          "restart announces pending run 2 and waits",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", pending " + num(s.pendingRunId));
    took = waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; }, &s);
    check(took >= 0, "run 2 starts after the new hand-sim echoes", num(took) + " ms");
    check(s.forceWaiting >= 1 && s.lastWaitingEcho != 2,
          "its sample without the echo was answered waiting and did not start run 2",
          num(s.forceWaiting) + " waiting, echo " + num(s.lastWaitingEcho));
    check(s.lastForce == 0, "run 2 starts on the reset force reading", "lastForce " + num(s.lastForce));
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);
    finish(sup);
}

// restartGripping() with hand-sim: a restart while the simulated hand still grips starts a
// new trial from rest. The gripping sample with the old echo starts nothing; hand-sim resets
// its plant on the pending id, and run 2 starts on the first sample taken after that. The
// plant's own pose is on hand-sim's stdout ("first sample with echo 2").
void simRestartGripping() {
    const pid_t sup = startSupervisor("sim-restart-gripping");
    const pid_t sim = startHandSim();
    expectRun("run 1 starts once hand-sim echoes pending run 1", msg::Run::Running, 500);
    msg::StatusReply s = status();
    check(s.runId == 1 && s.forceWaiting >= 1 && s.lastWaitingEcho == 0,
          "power-on: a sample without the echo was answered waiting first",
          "run id " + num(s.runId) + ", " + num(s.forceWaiting) + " waiting, echo " + num(s.lastWaitingEcho));
    const pid_t p1 = startProducer("2:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    long took = waitFor(2000, [](const msg::StatusReply& r) { return r.lastForce > p::holdThreshold; }, &s);
    check(took >= 0, "hand closes on the object and force rises above the hold threshold",
          num(took) + " ms, force " + num(s.lastForce));

    printf("scenario   -- stop hand-sim with SIGSTOP, then the producer\n");
    kill(sim, SIGSTOP);
    expectRun("stale force latches FAILED", msg::Run::Failed, 400);
    stopChild(p1);  // nothing moves the hand at the start of run 2

    printf("scenario   -- force feedback returns, still gripping\n");
    kill(sim, SIGCONT);
    sleepMs(200);
    s = status();
    check(s.run == msg::Run::Failed && s.runId == 1 && s.pendingRunId == 0,
          "returning feedback does not resume the run; no run pending while FAILED",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId) + ", pending " +
              num(s.pendingRunId));

    printf("scenario   -- explicit restart\n");
    msg::Simple restart{msg::kRestart, 0};
    request(restart);
    s = status();  // a force sample may already have been handled since the restart
    check(s.run == msg::Run::WaitingForForce && s.pendingRunId == 2,
          "restart announces pending run 2 and waits",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", pending " + num(s.pendingRunId));
    took = waitFor(500, [](const msg::StatusReply& r) { return r.run == msg::Run::Running && r.runId == 2; }, &s);
    check(took >= 0, "run 2 starts after hand-sim resets and echoes", num(took) + " ms");
    check(s.forceWaiting >= 1 && s.lastWaitingForce > p::holdThreshold && s.lastWaitingEcho == 1,
          "the gripping sample with the old echo was answered waiting and did not start run 2",
          num(s.forceWaiting) + " waiting, last value " + num(s.lastWaitingForce) + ", echo " +
              num(s.lastWaitingEcho));
    check(s.lastForce == 0, "run 2 starts on the reset force reading", "lastForce " + num(s.lastForce));
    check(s.target == 0 && s.thumb == 0 && s.fingers[0] == 0 && s.fingers[1] == 0 && s.fingers[2] == 0 &&
              s.fingers[3] == 0 && s.startup == 1,
          "run 2 starts with all targets at rest", "target " + num(s.target) + ", joints " + joints(s));

    // No producer yet: the targets of run 1 must not move the plant in run 2.
    std::uint32_t largest = 0;
    const std::uint64_t start = nowMs();
    while (nowMs() - start < 200) {
        s = status();
        if (s.lastForce > largest) largest = s.lastForce;
        sleepMs(2);
    }
    check(largest == 0 && s.run == msg::Run::Running && s.runId == 2,
          "with no producer the force stays 0: old targets do not move the plant",
          "largest force " + num(largest) + " over 200 ms");

    printf("scenario   -- a producer sends a full streak\n");
    startProducer("1:0:20");
    expectMode("run 2 reaches ACTIVE through the power-on streak", kActive, 1000);
    finish(sup);
}

// ---- /dev/emg: the resource manager alone, no supervisor -------------------------------

// The file the emg scenarios replay: 8 channels, 2048 Hz, 3 segments of 2560 samples, sample
// value (sourceIndex * 8 + channel) & 0x7fff, so a reader can tell from the data alone which
// part of the file it was given. Written to <out-dir>/synthetic.emg with its joins file;
// qnx/run-scenarios.sh hands both to tests/check_emg_hops.py.
const std::uint16_t kEmgChannels = 8;
const std::uint32_t kEmgRate = 2048;
const std::uint64_t kEmgSegment = 2560;
const std::uint64_t kEmgSegments = 3;
const char* const kEmgPath = "/dev/emg";
int gReaders = 0;

std::string emgFile() { return gOut + "/synthetic.emg"; }
std::string joinsFile() { return gOut + "/synthetic.joins"; }

void writeFileOrDie(const std::string& path, const void* data, std::size_t size) {
    FILE* f = fopen(path.c_str(), "wb");
    if (f == nullptr || fwrite(data, 1, size, f) != size || fclose(f) != 0) {
        fprintf(stderr, "scenario: cannot write %s\n", path.c_str());
        exit(2);
    }
}

void writeSyntheticEmg() {
    const std::uint64_t frames = kEmgSegment * kEmgSegments;
    std::vector<unsigned char> bytes(32 + frames * kEmgChannels * 2, 0);
    const std::uint16_t version = 1;
    const double scaleMv = 5e-4;
    std::memcpy(&bytes[0], "SEMG", 4);
    std::memcpy(&bytes[4], &version, 2);
    std::memcpy(&bytes[6], &kEmgChannels, 2);
    std::memcpy(&bytes[8], &kEmgRate, 4);
    std::memcpy(&bytes[16], &scaleMv, 8);
    std::memcpy(&bytes[24], &frames, 8);
    for (std::uint64_t i = 0; i < frames; ++i) {
        for (std::uint16_t ch = 0; ch < kEmgChannels; ++ch) {
            const std::int16_t v = static_cast<std::int16_t>((i * 8 + ch) & 0x7fff);
            std::memcpy(&bytes[32 + (i * kEmgChannels + ch) * 2], &v, 2);
        }
    }
    writeFileOrDie(emgFile(), bytes.data(), bytes.size());
    std::string joins;
    for (std::uint64_t s = 1; s < kEmgSegments; ++s) joins += num(static_cast<long>(s * kEmgSegment)) + "\n";
    writeFileOrDie(joinsFile(), joins.data(), joins.size());
}

// Wait for a child to exit. Returns its exit status, 128 + signal, or -1 after the timeout
// (the child is then killed).
int waitExit(pid_t pid, long timeoutMs) {
    const std::uint64_t start = nowMs();
    int st = 0;
    for (;;) {
        const pid_t got = waitpid(pid, &st, WNOHANG);
        if (got == pid) break;
        if (nowMs() - start > static_cast<std::uint64_t>(timeoutMs)) {
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            st = -1;
            break;
        }
        sleepMs(5);
    }
    for (pid_t& c : gChildren)
        if (c == pid) c = -1;
    if (st == -1) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

bool emgPathExists() { return access(kEmgPath, F_OK) == 0; }

// Without `file`: the synthetic file and its joins. With `file`: that file, and `joins` if given.
pid_t startResmgr(const std::string& name, const std::vector<std::string>& extra = {}, const std::string& file = "",
                  const std::string& joins = "") {
    gScenario = name;
    gReaders = 0;
    std::vector<std::string> args = {"emg-resmgr", "-f", file.empty() ? emgFile() : file};
    if (file.empty()) {
        writeSyntheticEmg();
        args.insert(args.end(), {"-j", joinsFile()});
    } else if (!joins.empty()) {
        args.insert(args.end(), {"-j", joins});
    }
    args.insert(args.end(), extra.begin(), extra.end());
    const pid_t pid = spawn(args);
    for (int i = 0; i < 400 && !emgPathExists(); ++i) sleepMs(5);
    if (!emgPathExists()) {
        fprintf(stderr, "scenario: emg-resmgr did not attach %s\n", kEmgPath);
        exit(2);
    }
    return pid;
}

// Stop everything the scenario started and wait until the path is gone, so that the next
// scenario's readers cannot open a resource manager that is on its way out.
void finishEmg() {
    for (pid_t& c : gChildren) {
        if (c != -1) {
            kill(c, SIGKILL);
            waitpid(c, nullptr, 0);
        }
    }
    gChildren.clear();
    for (int i = 0; i < 400 && emgPathExists(); ++i) sleepMs(5);
    check(!emgPathExists(), "the path is gone once the resource manager is stopped",
          emgPathExists() ? "still there" : "gone");
}

pid_t startReader(const std::vector<std::string>& extra, std::string* file = nullptr) {
    const std::string path = gOut + "/" + gScenario + ".reader." + num(++gReaders) + ".hops";
    if (file != nullptr) *file = path;
    std::vector<std::string> args = {"emg_reader", "-r", path};
    args.insert(args.end(), extra.begin(), extra.end());
    return spawn(args);
}

// What a reader wrote (fixtures/emg_reader.cpp). The rules on the numbers themselves are
// checked on the host by tests/check_emg_hops.py; the scenarios look at counts and order.
struct HopLine {
    unsigned long long hop, firstSample, sourceIndex, completedNs;
    unsigned nSamples, flags, overruns;
    int dataOk;
    bool afterRewind;  // a W line came somewhere before this hop
};

struct Hops {
    bool opened = false, info = false;
    unsigned long long openHead = 0, openNs = 0, overrunsTotal = 0;
    int rewinds = 0;
    std::vector<HopLine> hops;
};

Hops readHops(const std::string& path) {
    Hops h;
    FILE* f = fopen(path.c_str(), "r");
    if (f == nullptr) return h;
    char line[256];
    while (fgets(line, sizeof line, f) != nullptr) {
        HopLine l{};
        unsigned long long a = 0, b = 0, c = 0;
        if (sscanf(line, "O %llu %llu", &a, &b) == 2) {
            h.opened = true;
            h.openHead = a;
            h.openNs = b;
        } else if (sscanf(line, "H %llu %llu %u %llu %u %u %llu %d", &l.hop, &l.firstSample, &l.nSamples,
                          &l.sourceIndex, &l.flags, &l.overruns, &l.completedNs, &l.dataOk) == 8) {
            l.afterRewind = h.rewinds > 0;
            h.hops.push_back(l);
        } else if (line[0] == 'W') {
            ++h.rewinds;
        } else if (sscanf(line, "I %llu %llu %llu", &a, &b, &c) == 3) {
            h.info = true;
            h.overrunsTotal = c;
        }
    }
    fclose(f);
    return h;
}

std::string hopRange(const Hops& h) {
    if (h.hops.empty()) return "no hops";
    return num(static_cast<long>(h.hops.size())) + " hops " + num(static_cast<long>(h.hops.front().hop)) + ".." +
           num(static_cast<long>(h.hops.back().hop));
}

bool allDataOk(const Hops& h) {
    for (const HopLine& l : h.hops)
        if (l.dataOk != 1) return false;
    return !h.hops.empty();
}

// A reader that opens 300 ms after the stream started gets none of the hops made before.
// First: a joins file that would put a join inside a hop is refused and nothing is attached.
void emgLiveHead() {
    gScenario = "emg-live-head";
    writeSyntheticEmg();
    const std::string badJoins = gOut + "/unaligned.joins";
    writeFileOrDie(badJoins, "2600\n", 5);
    printf("scenario   -- a joins file with an offset inside a hop\n");
    const pid_t refused = spawn({"emg-resmgr", "-f", emgFile(), "-j", badJoins});
    const int status = waitExit(refused, 2000);
    check(status > 0 && status < 128 && !emgPathExists(), "refused: exit status not 0, nothing attached at /dev/emg",
          "exit " + num(status) + ", path " + (emgPathExists() ? "present" : "absent"));

    printf("scenario   -- the stream runs for 300 ms, then a reader opens and takes 12 hops\n");
    startResmgr("emg-live-head");
    sleepMs(300);
    std::string file;
    const pid_t reader = startReader({"-c", "12"}, &file);
    const int rc = waitExit(reader, 3000);
    const Hops h = readHops(file);
    check(rc == 0 && h.info && h.hops.size() == 12, "the reader got 12 hops and the info reply",
          "exit " + num(rc) + ", " + hopRange(h));
    if (!h.hops.empty()) {
        const HopLine& first = h.hops.front();
        check(h.openHead >= kEmgRate * 3 / 10 && first.hop > 5,
              "the open was made at least 300 ms of samples into the stream; earlier hops are not returned",
              "head at open " + num(static_cast<long>(h.openHead)) + ", first hop " + num(static_cast<long>(first.hop)));
        check(first.firstSample >= h.openHead && first.firstSample - h.openHead < 103,
              "the first hop starts at the next hop boundary at or after the head",
              "first sample " + num(static_cast<long>(first.firstSample)) + ", head " +
                  num(static_cast<long>(h.openHead)));
        check(h.hops.back().overruns == 0 && h.hops.back().hop == first.hop + 11 && allDataOk(h),
              "12 hops in a row, none lost, every sample as in the file", "overruns " + num(h.hops.back().overruns));
    }
    finishEmg();
}

// A reader that stops for 1000 ms with a ring of 8 hops loses the oldest and is told how many.
void emgOverrun() {
    startResmgr("emg-overrun", {"-n", "8"});
    printf("scenario   -- a reader takes 6 hops, sleeps 1000 ms, takes 12 more (ring of 8 hops)\n");
    std::string file;
    const pid_t reader = startReader({"-c", "18", "-s", "6:1000"}, &file);
    const int rc = waitExit(reader, 4000);
    const Hops h = readHops(file);
    check(rc == 0 && h.info && h.hops.size() == 18, "the reader got 18 hops and the info reply",
          "exit " + num(rc) + ", " + hopRange(h));
    if (h.hops.size() == 18) {
        const HopLine &before = h.hops[5], &after = h.hops[6];
        const long gap = static_cast<long>(after.hop - before.hop) - 1;
        check(gap >= 1 && before.overruns == 0 && after.overruns == static_cast<unsigned>(gap),
              "hops were dropped during the sleep, and the count on the next hop is exactly the gap",
              "hop " + num(static_cast<long>(before.hop)) + " then " + num(static_cast<long>(after.hop)) + ", overruns " +
                  num(after.overruns));
        // About 20 hops pass in the sleep and 8 are held: the reader resumes at the oldest held,
        // not at the head, so the 8 hops after the gap were all complete before it woke up.
        check(gap >= 8 && gap <= 16 && h.hops[13].completedNs <= h.hops[6].completedNs + 1000000000ull,
              "the oldest hops went and the 8 held were kept: the reader was not moved to the head",
              num(gap) + " dropped");
        bool contiguous = true;
        for (std::size_t i = 7; i < 18; ++i)
            if (h.hops[i].hop != h.hops[i - 1].hop + 1 || h.hops[i].overruns != after.overruns) contiguous = false;
        check(contiguous && allDataOk(h) && h.overrunsTotal == after.overruns,
              "after the overrun the hops are in a row again, the count stays, the data is the file's",
              "last hop " + num(static_cast<long>(h.hops.back().hop)) + ", total overruns " +
                  num(static_cast<long>(h.overrunsTotal)));
    }
    finishEmg();
}

// Reader A is killed while blocked in read(). The resource manager stays up and a new open
// continues the global count from the live head.
void emgReopen() {
    const pid_t resmgr = startResmgr("emg-reopen");
    std::string fileA, fileB;
    const pid_t a = startReader({}, &fileA);
    sleepMs(480);
    // A read returns within microseconds of a hop completing and the next hop is 50 ms away:
    // 5 ms after a new line appeared in A's file, A is blocked in read() again.
    const std::size_t seen = readHops(fileA).hops.size();
    for (int i = 0; i < 100 && readHops(fileA).hops.size() == seen; ++i) sleepMs(2);
    sleepMs(5);
    printf("scenario   -- kill reader A while it is blocked in read\n");
    stopChild(a);
    if (FILE* f = fopen(fileA.c_str(), "a")) {  // so the checker knows why there is no info line
        fputs("K\n", f);
        fclose(f);
    }
    const Hops ha = readHops(fileA);
    check(ha.hops.size() >= 5 && !ha.info, "reader A read hops until it was killed", hopRange(ha));
    sleepMs(120);
    check(waitpid(resmgr, nullptr, WNOHANG) == 0 && emgPathExists(), "the resource manager is still running",
          emgPathExists() ? "path present" : "path gone");

    printf("scenario   -- reader B opens and takes 8 hops\n");
    const pid_t b = startReader({"-c", "8"}, &fileB);
    const int rc = waitExit(b, 3000);
    const Hops hb = readHops(fileB);
    check(rc == 0 && hb.info && hb.hops.size() == 8, "reader B got 8 hops and the info reply",
          "exit " + num(rc) + ", " + hopRange(hb));
    if (!ha.hops.empty() && !hb.hops.empty()) {
        const HopLine& first = hb.hops.front();
        check(first.hop > ha.hops.back().hop + 1 && first.firstSample >= hb.openHead &&
                  first.firstSample - hb.openHead < 103,
              "B's hop numbers continue the global count, from the head at its own open",
              "A's last hop " + num(static_cast<long>(ha.hops.back().hop)) + ", B's first " +
                  num(static_cast<long>(first.hop)));
        check(hb.hops.back().overruns == 0 && hb.overrunsTotal == 0 && allDataOk(hb),
              "nothing was counted as lost for either reader", "total overruns " + num(static_cast<long>(hb.overrunsTotal)));
    }
    finishEmg();
}

// A reader crosses both joins and the end of the file, then rewinds.
void emgRewindJoins() {
    startResmgr("emg-rewind-joins");
    printf("scenario   -- a reader takes 80 hops (the file is 75), rewinds, takes 10 more\n");
    std::string file;
    const pid_t reader = startReader({"-c", "90", "-w", "80"}, &file);
    const int rc = waitExit(reader, 8000);
    const Hops h = readHops(file);
    check(rc == 0 && h.info && h.hops.size() == 90 && h.rewinds == 1, "the reader got 90 hops and sent one rewind",
          "exit " + num(rc) + ", " + hopRange(h));
    if (h.hops.size() == 90) {
        std::string starts;
        bool sawJoin1 = false, sawJoin2 = false, sawWrap = false, sawRewind = false, numbersContinue = true;
        for (std::size_t i = 0; i < h.hops.size(); ++i) {
            const HopLine& l = h.hops[i];
            if (i > 0 && l.hop != h.hops[i - 1].hop + 1) numbersContinue = false;
            if ((l.flags & 1u) == 0) continue;
            starts += (starts.empty() ? "" : ", ") + num(static_cast<long>(l.hop)) + "@" +
                      num(static_cast<long>(l.sourceIndex));
            if (!l.afterRewind && l.sourceIndex == kEmgSegment) sawJoin1 = true;
            if (!l.afterRewind && l.sourceIndex == 2 * kEmgSegment) sawJoin2 = true;
            if (!l.afterRewind && l.sourceIndex == 0) sawWrap = true;
            // 80 hops is not a multiple of 75: a hop at source 0 here is the rewind, not a wrap.
            if (l.afterRewind && l.sourceIndex == 0) sawRewind = true;
        }
        check(sawJoin1 && sawJoin2 && sawWrap, "segment starts at both joins and at the wrap (hop@source)", starts);
        check(sawRewind, "after the rewind a hop starts at source 0", starts);
        check(numbersContinue && h.hops.back().overruns == 0 && allDataOk(h),
              "hop numbers run on across joins, wrap and rewind; nothing lost; every sample as in the file",
              hopRange(h));
    }
    finishEmg();
}

// ---- the classifier on the real pipeline: supervisor, hand-sim, emg-resmgr, classifier ------

// The curated replay of participant 18 (data/sample/), copied next to the binaries by
// qnx/run-scenarios.sh: rest, hand open, hand close, rest, 10240 samples each.
const std::uint64_t kReplaySegment = 10240;
const std::uint64_t kReplaySamples = 4 * kReplaySegment;
// clf-flatline: where the flat samples lie in the file writeFlatEmg() builds. The same numbers
// are given to tests/check_classifier.py in qnx/run-scenarios.sh.
const std::uint64_t kFlatFrom = 5120, kFlatStep = 7680, kFlatTo = 10240, kFlatFileSamples = 15360;

std::string replayFile() { return gBin + "/replay_p18.emg"; }
std::string replayJoins() { return gBin + "/replay_p18.joins"; }
// The second replay file, for launch-wrist-respawn only: rest, hand open, hand close, wrist
// extension, rest. The wrist trial is samples [kWristFrom, kWristTo).
std::string wristReplayFile() { return gBin + "/replay_p18_wrist.emg"; }
std::string wristReplayJoins() { return gBin + "/replay_p18_wrist.joins"; }
const std::uint64_t kWristFrom = 3 * kReplaySegment, kWristTo = 4 * kReplaySegment;
std::string flatFile() { return gOut + "/flat.emg"; }

// The first rest segment of the replay with a flat stretch in its middle: samples [0, 5120),
// 2560 samples all zero, 2560 samples with each channel at its own nonzero constant, then
// samples [5120, 10240). No joins.
void writeFlatEmg() {
    const std::size_t frame = kEmgChannels * 2;
    std::vector<unsigned char> in(32 + kReplaySegment * frame);
    FILE* f = fopen(replayFile().c_str(), "rb");
    std::uint16_t channels = 0;
    if (f != nullptr && fread(in.data(), 1, in.size(), f) == in.size()) std::memcpy(&channels, &in[6], 2);
    if (f != nullptr) fclose(f);
    if (channels != kEmgChannels || std::memcmp(in.data(), "SEMG", 4) != 0) {
        fprintf(stderr, "scenario: cannot read %s\n", replayFile().c_str());
        exit(2);
    }
    std::vector<unsigned char> out(32 + kFlatFileSamples * frame, 0);
    std::memcpy(&out[0], &in[0], 32);
    std::memcpy(&out[24], &kFlatFileSamples, 8);
    std::memcpy(&out[32], &in[32], kFlatFrom * frame);
    for (std::uint64_t i = kFlatStep; i < kFlatTo; ++i) {
        for (std::uint16_t ch = 0; ch < kEmgChannels; ++ch) {
            const std::int16_t v = static_cast<std::int16_t>((ch % 2 == 0 ? 1 : -1) * 150 * (ch + 1));
            std::memcpy(&out[32 + i * frame + ch * 2], &v, 2);
        }
    }
    std::memcpy(&out[32 + kFlatTo * frame], &in[32 + kFlatFrom * frame], (kReplaySegment - kFlatFrom) * frame);
    writeFileOrDie(flatFile(), out.data(), out.size());
}

// Start the classifier and make it the authorized producer session. Its first command comes
// four hops (200 ms) after its open at the earliest, so the authorization lands first. Its
// send record is named as a producer's; the windows record has the same name, `.windows`.
pid_t startClassifier(const std::vector<std::string>& extra = {}, std::string* windowsFile = nullptr) {
    const std::string sent = reportFile("producer", gProducers);
    const std::string windows = sent.substr(0, sent.size() - 5) + ".windows";
    if (windowsFile != nullptr) *windowsFile = windows;
    std::vector<std::string> args = {"classifier", "-r", sent, "-w", windows};
    args.insert(args.end(), extra.begin(), extra.end());
    const pid_t pid = spawn(args);
    authorize(msg::Role::Producer, pid);
    return pid;
}

// What a classifier wrote with -w (classifier/main.cpp). The rules on the numbers are checked
// on the host by tests/check_classifier.py; the scenarios look at counts, order and places.
struct WinLine {
    char kind = 0;            // O, G or W
    unsigned long long a = 0; // O: openHead; G: hop; W: firstHop
    unsigned long long openNs = 0;
    unsigned long long lastHop = 0, firstSample = 0, nSamples = 0, source = 0, ageUs = 0;
    bool overrun = false;     // G: reason
    bool flat = false;        // W: status
    long cls = -1;
    long gesture = -1;        // W, sent: the gesture sent (last column)
    long seq = -1;            // W, sent: the command's sequence number
};

std::vector<WinLine> readWindows(const std::string& path) {
    std::vector<WinLine> lines;
    FILE* f = fopen(path.c_str(), "r");
    if (f == nullptr) return lines;
    char line[256];
    while (fgets(line, sizeof line, f) != nullptr) {
        WinLine l;
        char word[16] = "", cls[16] = "", conf[16] = "", seq[16] = "", gesture[16] = "";
        if (sscanf(line, "O %llu %llu", &l.a, &l.openNs) == 2) {
            l.kind = 'O';
        } else if (sscanf(line, "G %llu %15s", &l.a, word) == 2) {
            l.kind = 'G';
            l.overrun = std::strcmp(word, "overrun") == 0;
        } else if (sscanf(line, "W %llu %llu %llu %llu %llu %15s %15s %15s %15s %llu %15s", &l.a, &l.lastHop, &l.firstSample,
                          &l.nSamples, &l.source, word, cls, conf, seq, &l.ageUs, gesture) >= 10) {
            l.kind = 'W';
            l.flat = std::strcmp(word, "flat") == 0;
            if (!l.flat) l.cls = std::strtol(cls, nullptr, 10);
            if (!l.flat) l.seq = std::strtol(seq, nullptr, 10);
            if (!l.flat && gesture[0] != 0) l.gesture = std::strtol(gesture, nullptr, 10);
        } else {
            continue;  // a line cut short by the kill
        }
        lines.push_back(l);
    }
    fclose(f);
    return lines;
}

struct WinCounts {
    long opens = 0, overruns = 0, segments = 0, sent = 0, flat = 0;
    long perClass[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

WinCounts countWindows(const std::vector<WinLine>& lines) {
    WinCounts c;
    for (const WinLine& l : lines) {
        if (l.kind == 'O') ++c.opens;
        else if (l.kind == 'G') ++(l.overrun ? c.overruns : c.segments);
        else if (l.flat) ++c.flat;
        else {
            ++c.sent;
            if (l.cls >= 0 && l.cls < 8) ++c.perClass[l.cls];
        }
    }
    return c;
}

std::string classCounts(const WinCounts& c) {
    std::string s = "sent by class:";
    for (int i = 0; i < 6; ++i) s += " " + num(i) + "=" + num(c.perClass[i]);
    return s;
}

// The first window after the open at lines[open]: its age at the send, and the time from the
// open to that send. The second is not one clock reading: it is the stream time from the head
// at the open to the end of the window (samples at 2048 Hz) plus the age. The age starts when
// the resource manager marked the last hop complete, which its 10 ms timer may do late.
std::string firstCommandTimes(const std::vector<WinLine>& lines, std::size_t open) {
    for (std::size_t i = open + 1; i < lines.size() && lines[i].kind != 'O'; ++i) {
        const WinLine& w = lines[i];
        if (w.kind != 'W') continue;
        const unsigned long long end = w.firstSample + w.nSamples;
        const unsigned long long streamUs = (end - lines[open].a) * 1000000ull / kEmgRate;
        return "first window hops " + num(static_cast<long>(w.a)) + ".." + num(static_cast<long>(w.lastHop)) +
               ", age at the send " + num(static_cast<long>(w.ageUs)) + " us, open to first command about " +
               num(static_cast<long>((streamUs + w.ageUs) / 1000)) + " ms (QEMU guest times)";
    }
    return "no window after the open";
}

// The four pieces every clf-* scenario starts with. The resource manager is given `file`.
struct Pipeline {
    pid_t supervisor;
    std::uint64_t streamStartMs;  // when /dev/emg appeared: the stream is at most a few ms older
};

Pipeline startPipeline(const std::string& name, const std::string& file, const std::string& joins,
                       const std::vector<std::string>& resmgrExtra = {}) {
    Pipeline pl{};
    pl.supervisor = startSupervisor(name);
    startHandSim();
    expectRun("run starts once hand-sim echoes pending run 1", msg::Run::Running, 500);
    startResmgr(name, resmgrExtra, file, joins);
    pl.streamStartMs = nowMs();
    return pl;
}

void sleepUntil(std::uint64_t ms) {
    const std::uint64_t now = nowMs();
    if (ms > now) sleepMs(static_cast<long>(ms - now));
}

// Readers of /dev/emg are stopped before the resource manager, newest child first, so that no
// classifier ends on a failed read.
void finishPipeline(const Pipeline& pl) {
    for (std::size_t i = gChildren.size(); i-- > 0;) {
        if (gChildren[i] == -1 || gChildren[i] == pl.supervisor) continue;
        kill(gChildren[i], SIGKILL);
        waitpid(gChildren[i], nullptr, 0);
        gChildren[i] = -1;
    }
    finish(pl.supervisor);
    finishEmg();
}

// Gestures of the commands in the supervisor's log (trace kind 1), as counts per gesture.
std::vector<long> loggedGestures(const std::string& name) {
    std::vector<long> counts(8, 0);
    FILE* f = fopen((gOut + "/" + name + ".trace").c_str(), "r");
    if (f == nullptr) return counts;
    char line[512];
    while (fgets(line, sizeof line, f) != nullptr) {
        long kind = 0, seq = 0, gesture = 0;
        if (sscanf(line, "%ld %ld %ld", &kind, &seq, &gesture) == 3 && kind == 1 && gesture >= 0 && gesture < 8)
            ++counts[static_cast<std::size_t>(gesture)];
    }
    fclose(f);
    return counts;
}

// The replay with its joins, once through and past the wrap, then a rewind.
void clfReplay() {
    const Pipeline pl = startPipeline("clf-replay", replayFile(), replayJoins());
    printf("scenario   -- the stream runs for 300 ms, then the classifier starts\n");
    sleepMs(300);
    std::string file;
    startClassifier({}, &file);
    expectMode("ACTIVE during the first rest segment", kActive, 3000);
    check(nowMs() - pl.streamStartMs < 5000, "that was inside the first 5 s of the stream",
          num(static_cast<long>(nowMs() - pl.streamStartMs)) + " ms after the stream started");

    printf("scenario   -- three joins and the wrap (21.5 s of stream), then a reader sends the rewind\n");
    sleepUntil(pl.streamStartMs + 21500);
    std::string hopsFile;
    const pid_t reader = startReader({"-c", "2", "-w", "1"}, &hopsFile);
    const int rc = waitExit(reader, 2000);
    check(rc == 0 && readHops(hopsFile).rewinds == 1, "the reader sent one rewind", "exit " + num(rc));
    sleepMs(2000);
    finishPipeline(pl);

    const std::vector<WinLine> lines = readWindows(file);
    const WinCounts c = countWindows(lines);
    // Source position of the first window after each segment start, in order, and whether that
    // window starts at the segment-start hop (three hops without a window).
    std::string starts;
    std::vector<unsigned long long> sources;
    bool threeHops = true;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].kind != 'G' || lines[i].overrun) continue;
        if (i + 1 >= lines.size() || lines[i + 1].kind != 'W') continue;
        const WinLine& w = lines[i + 1];
        if (w.a != lines[i].a || w.lastHop != lines[i].a + 3) threeHops = false;
        if (i > 0 && lines[i - 1].kind == 'W' && lines[i - 1].lastHop + 1 != lines[i].a) threeHops = false;
        sources.push_back(w.source);
        starts += (starts.empty() ? "" : ", ") + num(static_cast<long>(lines[i].a)) + "@" + num(static_cast<long>(w.source));
    }
    const std::vector<unsigned long long> want = {kReplaySegment, 2 * kReplaySegment, 3 * kReplaySegment, 0, 0};
    check(c.opens == 1 && c.overruns == 0, "one open, no overrun",
          num(c.opens) + " open(s), " + num(c.overruns) + " overrun gap(s)");
    check(sources == want, "a window was dropped at the three joins, at the wrap and at the rewind (hop@source)", starts);
    check(threeHops && c.segments == 5,
          "after each, exactly three hops without a window; the next window starts at the segment start",
          num(c.segments) + " segment start(s)");
    // The rewind is not a wrap: the wrap comes at a multiple of the file length, the rewind does not.
    if (sources == want) {
        unsigned long long firstSamples[2] = {0, 0};
        int n = 0;
        for (std::size_t i = 0; i + 1 < lines.size(); ++i)
            if (lines[i].kind == 'G' && lines[i + 1].kind == 'W' && lines[i + 1].source == 0 && n < 2)
                firstSamples[n++] = lines[i + 1].firstSample;
        check(firstSamples[0] == kReplaySamples && firstSamples[1] > kReplaySamples && firstSamples[1] % kReplaySamples != 0,
              "the fourth is the wrap (global sample 40960), the fifth the rewind",
              "global samples " + num(static_cast<long>(firstSamples[0])) + " and " + num(static_cast<long>(firstSamples[1])));
    }
    const std::vector<long> logged = loggedGestures("clf-replay");
    check(logged[0] > 0 && logged[1] > 0 && logged[2] > 0, "commands with gesture 0, 1 and 2 are in the supervisor log",
          "logged 0=" + num(logged[0]) + " 1=" + num(logged[1]) + " 2=" + num(logged[2]) + " 3=" + num(logged[3]) +
              " 4=" + num(logged[4]) + " 5=" + num(logged[5]) + "; " + classCounts(c));
    check(c.flat == 0, "no window of the recording is exactly flat", num(c.flat) + " flat");
    printf("scenario   info  clf-replay: %s\n", firstCommandTimes(lines, 0).c_str());
}

// The classifier stops reading for 1000 ms with a ring of 8 hops: it loses hops, drops its
// window, opens again and warms up from the live head. The supervisor's deadline covers the pause.
void clfOverrun() {
    const Pipeline pl = startPipeline("clf-overrun", replayFile(), replayJoins(), {"-n", "8"});
    std::string file;
    const std::uint64_t started = nowMs();
    startClassifier({"-s", "30:1000"}, &file);
    expectMode("ACTIVE before the pause", kActive, 1200);
    printf("scenario   -- the classifier sleeps 1000 ms after its 30th hop (about 1.5 s after its open)\n");
    sleepUntil(started + 1900);
    msg::StatusReply s = status();
    const bool away = neverActive(300);
    check(away && s.run == msg::Run::Running, "the supervisor is not ACTIVE in the middle of the pause (deadline)",
          std::string(kModeNames[s.mode]) + ", " + num(s.ticksSinceValid) + " ticks since a valid command");
    expectMode("ACTIVE again after the classifier warmed up from the live head", kActive, 3000);
    sleepMs(300);
    finishPipeline(pl);

    const std::vector<WinLine> lines = readWindows(file);
    const WinCounts c = countWindows(lines);
    check(c.overruns >= 1 && c.opens == c.overruns + 1, "the window was dropped at an overrun and the device opened again",
          num(c.overruns) + " overrun gap(s), " + num(c.opens) + " open(s)");
    for (std::size_t i = 0; i + 1 < lines.size(); ++i) {
        if (lines[i].kind != 'G' || !lines[i].overrun || lines[i + 1].kind != 'O') continue;
        unsigned long long lastBefore = 0;
        for (std::size_t k = 0; k < i; ++k)
            if (lines[k].kind == 'W') lastBefore = lines[k].lastHop;
        const WinLine* next = nullptr;
        for (std::size_t k = i + 2; k < lines.size() && next == nullptr; ++k)
            if (lines[k].kind == 'W') next = &lines[k];
        check(next != nullptr && next->firstSample >= lines[i + 1].a && next->a > lines[i].a,
              "the next window holds only hops from after the reopen",
              "last window before ended at hop " + num(static_cast<long>(lastBefore)) + ", gap seen at hop " +
                  num(static_cast<long>(lines[i].a)) + ", head at the reopen " + num(static_cast<long>(lines[i + 1].a)) +
                  (next != nullptr ? ", next window from hop " + num(static_cast<long>(next->a)) + " (sample " +
                                         num(static_cast<long>(next->firstSample)) + ")"
                                   : ", no window after it"));
        printf("scenario   info  clf-overrun after the reopen: %s\n", firstCommandTimes(lines, i + 1).c_str());
        break;
    }
}

// Classifier A is killed; B is started and authorized 300 ms later and warms up from the live head.
void clfRestart() {
    const Pipeline pl = startPipeline("clf-restart", replayFile(), replayJoins());
    std::string fileA, fileB;
    const pid_t a = startClassifier({}, &fileA);
    expectMode("ACTIVE with classifier A", kActive, 1200);
    sleepMs(500);
    printf("scenario   -- kill classifier A; start and authorize B 300 ms later\n");
    stopChild(a);
    const std::uint64_t killed = nowMs();
    msg::StatusReply s{};
    const long left = waitFor(280, [](const msg::StatusReply& r) { return r.mode != kActive; }, &s);
    check(left >= 0 && s.run == msg::Run::Running, "the supervisor leaves ACTIVE when the commands stop (deadline)",
          left >= 0 ? std::string(kModeNames[s.mode]) + " after " + num(left) + " ms" : "still ACTIVE");
    sleepUntil(killed + 300);
    startClassifier({}, &fileB);
    expectMode("ACTIVE again with classifier B", kActive, 2000);
    sleepMs(300);
    finishPipeline(pl);

    const std::vector<WinLine> la = readWindows(fileA), lb = readWindows(fileB);
    unsigned long long lastA = 0;
    for (const WinLine& l : la)
        if (l.kind == 'W') lastA = l.lastHop;
    const WinLine* firstB = nullptr;
    for (const WinLine& l : lb)
        if (l.kind == 'W' && firstB == nullptr) firstB = &l;
    const bool opened = !lb.empty() && lb[0].kind == 'O';
    check(lastA > 0 && firstB != nullptr && opened && firstB->a > lastA && firstB->firstSample >= lb[0].a,
          "B's first window starts above A's last hop and at or after the head at B's open",
          "A's last hop " + num(static_cast<long>(lastA)) +
              (firstB != nullptr && opened ? ", B's head at open " + num(static_cast<long>(lb[0].a)) + ", first window from hop " +
                                                 num(static_cast<long>(firstB->a)) + " (sample " +
                                                 num(static_cast<long>(firstB->firstSample)) + ")"
                                           : ", B has no window"));
    const WinCounts cb = countWindows(lb);
    check(cb.opens == 1 && cb.overruns == 0, "B opened once and lost nothing", num(cb.opens) + " open(s), " + num(cb.overruns) + " overrun gap(s)");
    printf("scenario   info  clf-restart A: %s\n", firstCommandTimes(la, 0).c_str());
    printf("scenario   info  clf-restart B: %s\n", firstCommandTimes(lb, 0).c_str());
}

// An exactly flat stretch in the stream: nothing is sent for the flat windows, no rest command
// is made up, and the supervisor's deadline applies.
void clfFlatline() {
    writeFlatEmg();
    const Pipeline pl = startPipeline("clf-flatline", flatFile(), "");
    std::string file;
    startClassifier({}, &file);
    expectMode("ACTIVE on the real samples before the flat part", kActive, 1500);
    printf("scenario   -- flat from 2.5 s to 5.0 s of the stream: all zero, then each channel its own constant\n");
    sleepUntil(pl.streamStartMs + 2950);
    msg::StatusReply s = status();
    const std::uint32_t noRunBefore = s.commandsNoRun;
    const bool away = neverActive(1800);
    check(away && s.run == msg::Run::Running, "the supervisor is not ACTIVE during the flat part (deadline)",
          std::string(kModeNames[s.mode]) + " at 2.95 s, watched for 1800 ms");
    expectMode("ACTIVE again on the real samples after the flat part", kActive, 2000);
    s = status();
    check(s.run == msg::Run::Running && s.runId == 1 && s.commandsNoRun == noRunBefore, "the run went on throughout",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", run id " + num(s.runId));
    sleepMs(300);
    finishPipeline(pl);

    const std::vector<WinLine> lines = readWindows(file);
    const WinCounts c = countWindows(lines);
    bool inside = true, sentInside = false;
    for (const WinLine& l : lines) {
        if (l.kind != 'W') continue;
        const unsigned long long end = l.source + l.nSamples;
        const bool in = (l.source >= kFlatFrom && end <= kFlatStep) || (l.source >= kFlatStep && end <= kFlatTo);
        if (l.flat && !in) inside = false;
        if (!l.flat && in) sentInside = true;
    }
    // 25 hops in each flat half: 22 windows lie inside it.
    check(c.flat == 44 && inside && !sentInside,
          "the 44 windows inside the zero half and the constant half are flat, and no other",
          num(c.flat) + " flat, " + num(c.sent) + " sent");
    // The sends: one S line per `sent` window and none for a flat one.
    long sends = 0;
    const std::string sentFile = file.substr(0, file.size() - 8) + ".sent";
    if (FILE* f = fopen(sentFile.c_str(), "r")) {
        char line[128];
        while (fgets(line, sizeof line, f) != nullptr)
            if (line[0] == 'S') ++sends;
        fclose(f);
    }
    check(sends == c.sent || sends == c.sent - 1, "nothing was sent for a flat window: one send per scored window",
          num(sends) + " send(s), " + num(c.sent) + " scored window(s); " + classCounts(c));
}

// ---- the launcher in the launcher's place ----------------------------------------------
//
// In launch-* scenarios this program is not the supervisor's parent and never opens the
// supervisor's name. It starts `launcher`, reads the launcher's own log file, asks the
// launcher for a restart, a classifier kill, a classifier freeze or a sensor fault through `faultctl`, and sends the launcher its
// stop signal. A fault that no launcher request covers yet is the scenario's own act on a pid
// from the launcher's spawn line.

struct Launched {
    pid_t pid = -1;
    std::string logFile;   // <out>/<name>.launcher
    pthread_t reader{};
    int readFd = -1;
};

pthread_mutex_t gCapturedLock = PTHREAD_MUTEX_INITIALIZER;
std::string gCaptured;  // stdout of the launcher and of everything it started

// Passes the launcher's pipe on to this program's stdout and keeps a copy. Lines that start
// with "@" (the launcher's -s lines) are kept but not passed on.
void* captureOutput(void* arg) {
    const int fd = *static_cast<int*>(arg);
    char buf[1024];
    bool lineStart = true, skipping = false;
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; ++i) {
            if (lineStart) skipping = buf[i] == '@';
            if (!skipping) fputc(buf[i], stdout);
            lineStart = buf[i] == '\n';
        }
        pthread_mutex_lock(&gCapturedLock);
        gCaptured.append(buf, static_cast<std::size_t>(n));
        pthread_mutex_unlock(&gCapturedLock);
    }
    fflush(stdout);
    return nullptr;
}

// Start `launcher -b <bin> <extra>` with its stdout (and so its children's) on a pipe.
// `l` must outlive the reader thread: finishLauncher() joins it. `withStderr`: stderr too, so
// that what the children say there (the classifier's signal lines) is in gCaptured.
void startLauncher(Launched& l, const std::string& name, const std::vector<std::string>& extra, bool withStderr = false) {
    gScenario = name;
    l.logFile = gOut + "/" + name + ".launcher";
    pthread_mutex_lock(&gCapturedLock);
    gCaptured.clear();
    pthread_mutex_unlock(&gCapturedLock);
    int fds[2];
    if (pipe(fds) != 0) {
        fprintf(stderr, "scenario: pipe: %s\n", strerror(errno));
        exit(2);
    }
    std::vector<std::string> args = {"launcher", "-b", gBin};
    args.insert(args.end(), extra.begin(), extra.end());
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
    if (withStderr) posix_spawn_file_actions_adddup2(&fa, fds[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    const std::string path = gBin + "/launcher";
    fflush(stdout);
    const int rc = posix_spawn(&l.pid, path.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        fprintf(stderr, "scenario: cannot start %s: %s\n", path.c_str(), strerror(rc));
        exit(2);
    }
    l.readFd = fds[0];
    pthread_create(&l.reader, nullptr, captureOutput, &l.readFd);
}

std::vector<std::string> readLines(const std::string& path) {
    std::vector<std::string> lines;
    FILE* f = fopen(path.c_str(), "r");
    if (f == nullptr) return lines;
    char line[512];
    while (fgets(line, sizeof line, f) != nullptr) {
        std::string s = line;
        if (s.empty() || s.back() != '\n') break;  // a line still being written
        s.pop_back();
        lines.push_back(s);
    }
    fclose(f);
    return lines;
}

// Poll `file` until a line after line number `after` (1-based; 0: from the top) holds `text`
// and, if `without` is given, does not hold `without`. Returns that line's number, or -1 after
// the timeout. timeoutMs 0: look once.
long waitForLine(const std::string& file, const std::string& text, long timeoutMs, std::string* found = nullptr,
                 long after = 0, const std::string& without = "") {
    const std::uint64_t start = nowMs();
    for (;;) {
        const std::vector<std::string> lines = readLines(file);
        for (std::size_t i = static_cast<std::size_t>(after < 0 ? 0 : after); i < lines.size(); ++i) {
            if (lines[i].find(text) == std::string::npos) continue;
            if (!without.empty() && lines[i].find(without) != std::string::npos) continue;
            if (found != nullptr) *found = lines[i];
            return static_cast<long>(i) + 1;
        }
        if (nowMs() - start >= static_cast<std::uint64_t>(timeoutMs)) return -1;
        sleepMs(5);
    }
}

// "launcher     1234 ms  text": the stamp, and the text.
long stampMs(const std::string& line) {
    long ms = -1;
    sscanf(line.c_str(), "launcher %ld ms", &ms);
    return ms;
}

std::string lineText(const std::string& line) {
    const std::size_t at = line.find(" ms  ");
    return at == std::string::npos ? line : line.substr(at + 5);
}

// The number after `key` in `line`, or -1.
long numberAfter(const std::string& line, const std::string& key) {
    const std::size_t at = line.find(key);
    if (at == std::string::npos) return -1;
    return std::strtol(line.c_str() + at + key.size(), nullptr, 10);
}

// The launcher's exit status after `sig`, then the end of its output. If it does not exit in
// time, it and every pid in its spawn lines are killed so that the next scenario starts clean.
int finishLauncher(Launched& l, int sig, long timeoutMs) {
    kill(l.pid, sig);
    const int rc = waitExit(l.pid, timeoutMs);
    if (rc == -1) {
        for (const std::string& line : readLines(l.logFile)) {
            const long pid = line.find("  spawn ") != std::string::npos ? numberAfter(line, " pid ") : -1;
            if (pid > 0) kill(static_cast<pid_t>(pid), SIGKILL);
        }
    }
    pthread_join(l.reader, nullptr);
    close(l.readFd);
    return rc;
}

// First fields of every line of a supervisor log: input kind and the mode after it. An "R"
// line (a run starts) has kind -1.
struct TraceLine {
    int kind = -1;
    int mode = -1;
};

std::vector<TraceLine> readTrace(const std::string& path) {
    std::vector<TraceLine> out;
    for (const std::string& line : readLines(path)) {
        TraceLine t;
        long a = 0, b = 0, c = 0;
        if (line != "R" && sscanf(line.c_str(), "%d %ld %ld %ld %d", &t.kind, &a, &b, &c, &t.mode) != 5) continue;
        out.push_back(t);
    }
    return out;
}

// Runs `faultctl <args>` and waits for it. Returns its exit status (-1: not ended in 3 s) and
// its output without the line end.
int faultctl(const std::vector<std::string>& args, std::string& said) {
    int fds[2];
    if (pipe(fds) != 0) {
        fprintf(stderr, "scenario: pipe: %s\n", strerror(errno));
        exit(2);
    }
    std::vector<std::string> all = {"faultctl"};
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (const std::string& a : all) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    const std::string path = gBin + "/faultctl";
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, path.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        fprintf(stderr, "scenario: cannot start %s: %s\n", path.c_str(), strerror(rc));
        exit(2);
    }
    const int status = waitExit(pid, 3000);
    said.clear();
    char buf[200];
    for (ssize_t n; (n = read(fds[0], buf, sizeof buf)) > 0;) said.append(buf, static_cast<std::size_t>(n));
    close(fds[0]);
    while (!said.empty() && said.back() == '\n') said.pop_back();
    std::string line = "faultctl";
    for (const std::string& a : args) line += " " + a;
    printf("scenario   -- %s -> %s (exit %d)\n", line.c_str(), said.c_str(), status);
    return status;
}

// One faultctl call checked against the answer it must print and its exit status.
void expectFaultctl(const std::vector<std::string>& args, const std::string& answer, int exitStatus, const char* what) {
    std::string said;
    const int status = faultctl(args, said);
    check(status == exitStatus && said == answer, what, said + ", exit " + num(status));
}

// The real pipeline under the launcher, every request through faultctl: classifier 1 is killed
// on request and the launcher starts and authorizes classifier 2; requests that name the wrong
// classifier, the wrong run or a run that has not failed are rejected, and SIGUSR1 and a
// malformed message do nothing; then hand-sim is stopped by the scenario until run 1 has
// Failed, a restart request starts run 2, a second one for run 1 is rejected; then a stop.
std::string kernelTypeText(pid_t pid);   // below, with launch-types

// The id the policy file in force gives a type name; -1: no policy file, or no such type.
long policyTypeId(const char* typeName) {
    secpol_file_t* policy = secpol_open(nullptr, 0);
    if (policy == nullptr) return -1;
    const std::uint32_t id = secpol_get_type_id(policy, typeName);
    secpol_close(policy);
    return id == SECPOL_INVALID_TYPE ? -1 : static_cast<long>(id);
}

// The lines of a file that contain `text`.
std::vector<std::string> linesWith(const std::string& file, const std::string& text) {
    std::vector<std::string> out;
    FILE* f = fopen(file.c_str(), "r");
    if (f == nullptr) return out;
    char buf[1024];
    while (fgets(buf, sizeof buf, f) != nullptr) {
        std::string one = buf;
        while (!one.empty() && (one.back() == '\n' || one.back() == '\r')) one.pop_back();
        if (one.find(text) != std::string::npos) out.push_back(one);
    }
    fclose(f);
    return out;
}

void launchKillRecover() {
    const std::string name = "launch-kill-recover";
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"});
    const std::string& log = l.logFile;
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0, "the pipeline the launcher started reaches ACTIVE", active1 > 0 ? lineText(line) : "no such line");
    std::string spawnLine, simLine;
    waitForLine(log, "spawn classifier 1 pid ", 0, &spawnLine);
    waitForLine(log, "spawn hand-sim pid ", 0, &simLine);
    const long clf1 = numberAfter(spawnLine, "spawn classifier 1 pid ");
    const long sim = numberAfter(simLine, "spawn hand-sim pid ");
    if (active1 < 0 || clf1 <= 0 || sim <= 0) {
        check(false, "classifier 1's and hand-sim's pids are in the launcher's log", spawnLine + "; " + simLine);
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    // The ids the policy file gives faultctl's type and `default`; the launcher's lines name ids.
    const long faultctlType = policyTypeId(launch::kFaultctlType);
    const long defaultType = policyTypeId("default");
    const std::string typed = " type " + num(faultctlType) + ": ";
    const bool limitSaid = waitForLine(log, "refused by the kernel to the classifier's and hand-sim's types; answered only to a caller of type " +
                                                std::string(launch::kFaultctlType) + " (id " + num(faultctlType) + ")", 0, &line) > 0;
    check(faultctlType > 0 && defaultType == 0 && limitSaid && waitForLine(log, "SIGUSR1 is ignored", 0) > 0,
          "the launcher's start lines say which types the kernel refuses the control name and that a request is answered only to faultctl's type, with the id the policy file gives it, and that SIGUSR1 is ignored",
          (limitSaid ? lineText(line) : std::string("no such line")) + "; policy file: " + launch::kFaultctlType + " is id " + num(faultctlType) +
              ", default is id " + num(defaultType));

    printf("scenario   -- 500 ms later: kill request for classifier 1 of run 1\n");
    sleepMs(500);
    expectFaultctl({"kill-classifier", "1", "1"}, "accepted", 0, "the launcher accepts the kill of classifier 1 in run 1");
    std::string askedLine, endedLine, leftLine, spawn2Line, auth2Line, active2Line;
    const long firstAsk = waitForLine(log, "request: kill-classifier run 1 classifier 1 from pid ", 1000, &askedLine, active1);
    check(firstAsk > 0 && askedLine.find(typed + "accepted") != std::string::npos,
          "the launcher's log has the request, the caller's type id (faultctl's) and its outcome",
          firstAsk > 0 ? lineText(askedLine) : "no such line");
    const long ended = waitForLine(log, "classifier 1 pid " + num(clf1) + " ended (signal 9)", 1000, &endedLine, active1);
    check(ended > 0, "the launcher reports the end of classifier 1", ended > 0 ? lineText(endedLine) : "no such line");
    const long left = waitForLine(log, "status ", 2000, &leftLine, ended, "mode=ACTIVE");
    const long spawn2 = waitForLine(log, "spawn classifier 2 pid ", 2000, &spawn2Line, ended);
    const long clf2 = numberAfter(spawn2Line, "spawn classifier 2 pid ");
    const long auth2 = waitForLine(log, "authorize producer: classifier 2 pid " + num(clf2) + ": ok", 1000, &auth2Line, spawn2);
    check(spawn2 > 0 && auth2 > 0 && clf2 > 0 && clf2 != clf1, "the launcher starts classifier 2 and authorizes it as the producer",
          auth2 > 0 ? lineText(auth2Line) : "spawn: " + lineText(spawn2Line));
    const long active2 = waitForLine(log, "mode=ACTIVE", 4000, &active2Line, auth2);
    check(left > ended && active2 > 0 && left < active2 && leftLine.find("run=Running runId=1") != std::string::npos &&
              active2Line.find("run=Running runId=1") != std::string::npos,
          "the supervisor leaves ACTIVE after the kill, run 1 goes on, and it is ACTIVE again with classifier 2",
          (left > 0 ? lineText(leftLine) : std::string("never left ACTIVE")) + "; then " +
              (active2 > 0 ? lineText(active2Line) : std::string("not ACTIVE again")));
    if (ended > 0 && auth2 > 0 && active2 > 0) {
        printf("scenario   info  launch-kill-recover: classifier 1's end seen by the launcher -> classifier 2 authorized %ld ms"
               " -> ACTIVE again %ld ms (launcher's stamps, 10 ms loop; QEMU guest times)\n",
               stampMs(auth2Line) - stampMs(endedLine), stampMs(active2Line) - stampMs(endedLine));
    }
    // Shown, not checked here; launch-types checks it.
    if (clf2 > 0) printf("scenario   info  launch-kill-recover: classifier 2 as the kernel reports it: %s\n", kernelTypeText(static_cast<pid_t>(clf2)).c_str());

    // Requests the launcher must refuse while run 1 is Running with classifier 2.
    expectFaultctl({"kill-classifier", "1", "1"}, "rejected: not the current classifier", 1,
                   "a kill that names classifier 1 again is rejected");
    expectFaultctl({"restart", "2"}, "rejected: not the current run", 1, "a restart of run 2 is rejected: run 1 is the current run");
    expectFaultctl({"restart", "1"}, "rejected: run not failed", 1, "a restart of run 1 is rejected while it is Running");
    std::string said;
    check(faultctl({"restart", "1; reboot"}, said) == 2 && faultctl({"dropout", "1"}, said) == 2,
          "faultctl sends nothing for a number that is not one, or an action it does not list", "exit 2 twice");

    printf("scenario   -- SIGUSR1 to the launcher: no longer a request\n");
    kill(l.pid, SIGUSR1);

    printf("scenario   -- a 3-byte message to the launcher's name\n");
    const int coid = name_open(control::kLauncherName, 0);
    const char three[3] = {1, 2, 3};
    const long sendRc = coid == -1 ? 0 : MsgSend(coid, three, sizeof three, nullptr, 0);
    const int sendErrno = errno;
    if (coid != -1) name_close(coid);
    const long malformed = waitForLine(log, "request: rejected: not a control request (3 byte(s)", 1000, &line, active2);
    check(coid != -1 && sendRc == -1 && sendErrno == EINVAL && malformed > 0,
          "a message of the wrong size is rejected with a log line",
          malformed > 0 ? lineText(line) : "no such line; send returned " + num(sendRc));

    // A request that is well formed and that the launcher would accept from faultctl (the same
    // words kill classifier 2), sent by this untyped runner itself.
    printf("scenario   -- a well-formed kill request for classifier 2 of run 1, sent by this untyped runner itself\n");
    {
        const int own = name_open(control::kLauncherName, 0);
        const control::Request ask{control::kRequestType, static_cast<std::uint16_t>(control::Action::KillClassifier), 1, 2};
        control::Reply answer{9, 9};
        const long rc = own == -1 ? -1 : MsgSend(own, &ask, sizeof ask, &answer, sizeof answer);
        const int rcErrno = errno;
        if (own != -1) name_close(own);
        const std::string answered = rc == -1 ? std::string("no answer: ") + strerror(rcErrno)
                                     : answer.result == 1 ? std::string("accepted")
                                     : std::string("rejected: ") + control::reasonText(static_cast<control::Reason>(answer.reason));
        check(own != -1 && rc != -1 && answer.result == 0 && answer.reason == static_cast<std::uint16_t>(control::Reason::CallerNotFaultctl) &&
                  answered == "rejected: caller's type is not faultctl's",
              "the kernel lets this untyped runner connect and send; the launcher itself answers its well-formed request `rejected: caller's type is not faultctl's` (reason 13)",
              answered);
        const std::string wanted = "request: kill-classifier run 1 classifier 2 from pid " + num(static_cast<long>(getpid())) +
                                   " type 0: rejected: caller's type is not faultctl's";
        const long refusedAt = waitForLine(log, wanted, 1000, &line, malformed);
        check(refusedAt > 0, "the launcher's log has that request with this runner's pid and type 0 and the refusal",
              refusedAt > 0 ? lineText(line) : "no such line: " + wanted);
    }

    sleepMs(300);
    const bool noneYet = waitForLine(log, "restart sent", 0) == -1 && waitForLine(log, "runId=2", 0) == -1;
    const bool clf2Gone = waitForLine(log, "classifier 2 pid " + num(clf2) + " ended", 0) > 0;
    check(noneYet && !clf2Gone && kill(static_cast<pid_t>(clf2), 0) == 0 && kill(l.pid, 0) == 0,
          "after all of that: no restart was sent, there is no run 2, classifier 2 and the launcher are alive",
          std::string(noneYet ? "no restart, no run 2" : "a restart or run 2 was found") + (clf2Gone ? ", classifier 2 ended" : ""));
    std::string stateLine;
    waitForLine(log, "status ", 0, &stateLine, active2 - 1);
    const long later = waitForLine(log, "status ", 0, nullptr, active2);
    check(later == -1, "the pipeline is unaffected: still ACTIVE in run 1, no status change since", later == -1 ? lineText(stateLine) : "status changed");

    // The fault that makes run 1 fail is the scenario's own act: the launcher has no such
    // request yet. hand-sim is stopped until the supervisor has latched the failure.
    printf("scenario   -- SIGSTOP to hand-sim (pid %ld, from the launcher's spawn line) until run 1 has Failed\n", sim);
    kill(static_cast<pid_t>(sim), SIGSTOP);
    std::string failedLine;
    const long failed = waitForLine(log, "run=Failed runId=1", 2000, &failedLine, active2);
    kill(static_cast<pid_t>(sim), SIGCONT);
    check(failed > 0, "run 1 fails while hand-sim is stopped", failed > 0 ? lineText(failedLine) : "not Failed in 2 s");
    sleepMs(100);

    expectFaultctl({"restart", "1"}, "accepted", 0, "the launcher accepts the restart of the Failed run 1");
    std::string sentLine, run2Line, active3Line;
    const long asked = waitForLine(log, "request: restart run 1 from pid ", 1000, &line, failed);
    const long sent = waitForLine(log, "restart sent to the supervisor: ok", 1000, &sentLine, asked);
    check(asked > 0 && sent > 0 && line.find(": accepted") != std::string::npos, "the launcher logs the request and passes it on as one restart",
          sent > 0 ? lineText(line) + "; " + lineText(sentLine) : "not sent");
    const long run2 = waitForLine(log, "run=Running runId=2", 2000, &run2Line, sent);
    check(run2 > 0, "run 2 starts after the restart, on hand-sim's echo", run2 > 0 ? lineText(run2Line) : "no run 2");
    const long active3 = waitForLine(log, "run=Running runId=2 mode=ACTIVE", 4000, &active3Line, sent);
    check(active3 > 0, "run 2 reaches ACTIVE with classifier 2", active3 > 0 ? lineText(active3Line) : "not ACTIVE in run 2");
    const int again = faultctl({"restart", "1"}, said);
    check(again == 1 && said.compare(0, 10, "rejected: ") == 0, "a second restart request for run 1 is rejected", said + ", exit " + num(again));
    {
        // Every request line so far: six faultctl calls reached the launcher (two more sent
        // nothing: exit 2), and the runner's own two messages.
        sleepMs(50);
        const std::vector<std::string> asks = linesWith(log, "  request: ");
        long fromFaultctl = 0, fromRunner = 0, other = 0;
        for (const std::string& one : asks) {
            if (one.find(" from pid ") == std::string::npos) ++other;
            else if (one.find(typed) != std::string::npos) ++fromFaultctl;
            else if (numberAfter(one, " from pid ") == static_cast<long>(getpid()) && one.find(" type 0") != std::string::npos) ++fromRunner;
            else ++other;
        }
        check(fromFaultctl == 6 && fromRunner == 2 && other == 0,
              "every request line names the caller's type: the six faultctl calls carry the id the policy file gives sh_faultctl_t, the runner's two messages type 0",
              num(fromFaultctl) + " line(s) with type " + num(faultctlType) + ", " + num(fromRunner) + " of this runner with type 0, " + num(other) + " other");
    }
    sleepMs(300);

    printf("scenario   -- SIGTERM to the launcher: stop request\n");
    const std::uint64_t stopAt = nowMs();
    const int rc = finishLauncher(l, SIGTERM, 2000);
    check(rc == 0, "the launcher exits 0 within 2 s", "exit " + num(rc) + " after " + num(static_cast<long>(nowMs() - stopAt)) + " ms");
    for (int i = 0; i < 400 && emgPathExists(); ++i) sleepMs(5);
    check(!emgPathExists(), "/dev/emg is gone", emgPathExists() ? "still there" : "gone");

    // The whole log, now complete.
    const std::vector<std::string> lines = readLines(log);
    long restartsSent = 0, firstRun2 = -1, spawns = 0, requests = 0, firstRequestMs = -1, lastRequestMs = -1;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].find("restart sent") != std::string::npos) ++restartsSent;
        if (lines[i].find("  request: ") != std::string::npos && lines[i].find("request: stop") == std::string::npos) {
            ++requests;
            lastRequestMs = stampMs(lines[i]);
            if (firstRequestMs < 0) firstRequestMs = lastRequestMs;
        }
        if (lines[i].find("runId=2") != std::string::npos && firstRun2 < 0) firstRun2 = static_cast<long>(i) + 1;
        if (lines[i].find("  spawn ") != std::string::npos) ++spawns;
    }
    check(restartsSent == 1 && firstRun2 > asked, "exactly one restart was sent in the whole log, and run 2 appears only after the request",
          num(restartsSent) + " sent; request on line " + num(asked) + ", first runId=2 on line " + num(firstRun2));
    check(requests == 8, "eight request lines: six from faultctl, one malformed and one refused for its caller's type, both of this runner", num(requests) + " request line(s)");
    check(spawns == 5, "five spawns in all: supervisor, hand-sim, emg-resmgr and two classifiers", num(spawns) + " spawn line(s)");

    // The supervisor's own lines: who it takes for its launcher, and whether it refused it.
    pthread_mutex_lock(&gCapturedLock);
    const std::string captured = gCaptured;
    pthread_mutex_unlock(&gCapturedLock);
    long supervisorSays = -1;
    bool refusedLauncher = false;
    long refusals = 0;
    // The launcher's "@status" lines (-s) carry the launcher's own time: while the requests
    // were coming in, the launcher kept getting the supervisor's status and writing it.
    long statusLines = 0, lastStatusMs = -1, largestGap = 0;
    for (std::size_t at = 0; at < captured.size();) {
        std::size_t end = captured.find('\n', at);
        if (end == std::string::npos) end = captured.size();
        const std::string one = captured.substr(at, end - at);
        at = end + 1;
        if (one.compare(0, 8, "@status ") == 0) {
            const long ms = numberAfter(one, "\"ms\":");
            if (ms >= firstRequestMs && lastStatusMs >= 0 && lastStatusMs <= lastRequestMs) {
                ++statusLines;
                if (ms - lastStatusMs > largestGap) largestGap = ms - lastStatusMs;
            }
            lastStatusMs = ms;
            continue;
        }
        if (one.compare(0, 10, "supervisor") != 0) continue;
        if (one.find("ready:") != std::string::npos) supervisorSays = numberAfter(one, "launcher pid ");
        if (one.find("REFUSED") != std::string::npos) {
            ++refusals;
            if (numberAfter(one, "from pid ") == static_cast<long>(l.pid)) refusedLauncher = true;
        }
    }
    check(supervisorSays == static_cast<long>(l.pid) && !refusedLauncher,
          "the supervisor's launcher pid is the launcher's pid, and no request of the launcher was refused",
          "supervisor says " + num(supervisorSays) + ", launcher is " + num(static_cast<long>(l.pid)) + ", " + num(refusals) +
              " REFUSED line(s) in all");

    check(statusLines >= 4 && largestGap <= 500, "status lines keep coming while requests are handled: no gap above 500 ms",
          num(statusLines) + " status line(s) from the first request to the last, largest gap " + num(largestGap) +
              " ms (launcher's time, QEMU guest)");

    // The supervisor's step log: in run 1 a session replacement while not ACTIVE, with ACTIVE
    // before and after it; and two runs.
    const std::vector<TraceLine> trace = readTrace(gOut + "/" + name + ".trace");
    long runs = 0, replacements = 0;
    bool activeBefore = false, replacedAway = false, activeAfter = false;
    for (const TraceLine& t : trace) {
        if (t.kind == -1) {
            ++runs;
            continue;
        }
        if (runs != 1) continue;
        if (t.kind == 4) {
            ++replacements;
            if (activeBefore && t.mode != kActive) replacedAway = true;
        } else if (t.mode == kActive) {
            (replacedAway ? activeAfter : activeBefore) = true;
        }
    }
    check(runs == 2 && replacedAway && activeAfter,
          "step log: run 1 was ACTIVE, the session was replaced while it was not, and it was ACTIVE again; then run 2",
          num(runs) + " run(s), " + num(replacements) + " session replacement(s) in run 1");

    // The two classifiers' window records, as in clf-restart.
    const std::string base = gOut + "/" + name + ".producer.";
    const std::vector<WinLine> la = readWindows(base + "1.windows"), lb = readWindows(base + "2.windows");
    unsigned long long lastA = 0;
    for (const WinLine& w : la)
        if (w.kind == 'W') lastA = w.lastHop;
    const WinLine* firstB = nullptr;
    for (const WinLine& w : lb)
        if (w.kind == 'W' && firstB == nullptr) firstB = &w;
    const bool opened = !lb.empty() && lb[0].kind == 'O';
    check(lastA > 0 && firstB != nullptr && opened && firstB->a > lastA && firstB->firstSample >= lb[0].a,
          "classifier 2's first window starts above classifier 1's last hop and at or after the head at its open",
          "1's last hop " + num(static_cast<long>(lastA)) +
              (firstB != nullptr && opened ? ", 2's head at open " + num(static_cast<long>(lb[0].a)) + ", first window from hop " +
                                                 num(static_cast<long>(firstB->a)) + " (sample " +
                                                 num(static_cast<long>(firstB->firstSample)) + ")"
                                           : ", 2 has no window"));
    printf("scenario   info  launch-kill-recover classifier 2: %s\n", firstCommandTimes(lb, 0).c_str());
}

// One record of the supervisor's step log with its time (<prefix>.trace and .times, written by
// writeLogs() in supervisor/wrapper.cpp when the supervisor exits): the fields
// launch-wrist-respawn reads.
struct StepLine {
    int kind = -1;   // -1: an "R" line (a run starts); else InputKind
    long a = 0, b = 0;   // command: seq, gesture; force: the reading
    int mode = -1;
    long target = -1, lastForce = -1;
    int reply = 0;
    unsigned long long timeUs = 0;
};

std::vector<StepLine> readSteps(const std::string& prefix) {
    std::vector<StepLine> out;
    const std::vector<std::string> trace = readLines(prefix + ".trace"), times = readLines(prefix + ".times");
    for (std::size_t i = 0; i < trace.size(); ++i) {
        StepLine t;
        if (trace[i] != "R") {
            long v[28];
            const char* p = trace[i].c_str();
            int n = 0;
            for (; n < 28; ++n) {
                char* end = nullptr;
                v[n] = std::strtol(p, &end, 10);
                if (end == p) break;
                p = end;
            }
            if (n != 28) continue;  // the INCOMPLETE marker, or a line that is not a record
            t.kind = static_cast<int>(v[0]);
            t.a = v[1];
            t.b = v[2];
            t.mode = static_cast<int>(v[4]);
            t.target = v[12];
            t.lastForce = v[18];
            t.reply = static_cast<int>(v[26]);
            if (i < times.size()) sscanf(times[i].c_str(), "%llu", &t.timeUs);
        }
        out.push_back(t);
    }
    return out;
}

// The sent windows of one record whose source index lies in the wrist trial.
std::vector<WinLine> wristWindows(const std::string& windowsFile) {
    std::vector<WinLine> out;
    for (const WinLine& w : readWindows(windowsFile))
        if (w.kind == 'W' && !w.flat && w.source >= kWristFrom && w.source < kWristTo) out.push_back(w);
    return out;
}

// The second replay file (rest, hand open, hand close, wrist extension, rest) on the real
// pipeline under the launcher. Places come from the source index of the classifiers' W lines,
// never from wall-clock time.
//   Control: classifier 1 predicted hand close before the wrist trial, so in the trial it
//   sends its wrist windows (class 5) as gesture 2 and the supervisor stays ACTIVE with target
//   2 (classifier/hold.h).
//   Then classifier 1 is killed inside the trial. Classifier 2 is a new process with no
//   remembered gesture: it sends its wrist windows as gesture 0 (rest).
// What the supervisor then does with the grip is recorded, not required: this is a known and
// accepted limit, and the scenario shows it as it is. Required only: a target that changed
// to rest did so after at least releaseStreak commands of classifier 2.
void launchWristRespawn() {
    const std::string name = "launch-wrist-respawn";
    const long kControlWindows = 10;
    const std::uint64_t kLatestKill = kWristFrom + 5120;   // 2.5 s into the wrist trial, in samples
    Launched l;
    startLauncher(l, name, {"-f", wristReplayFile(), "-j", wristReplayJoins(), "-o", gOut + "/" + name, "-s", "-c", "500"});
    const std::string& log = l.logFile;
    const std::string base = gOut + "/" + name + ".producer.";
    const std::string win1 = base + "1.windows", win2 = base + "2.windows";
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0, "the pipeline the launcher started on the second replay file reaches ACTIVE",
          active1 > 0 ? lineText(line) : "no such line");
    if (active1 < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }

    // Wait for classifier 1's first window of the wrist trial (15 s into the file).
    printf("scenario   -- waiting for classifier 1's first window of the wrist trial (sample %ld of the file, 15 s)\n",
           static_cast<long>(kWristFrom));
    std::vector<WinLine> wrist1;
    for (const std::uint64_t start = nowMs(); nowMs() - start < 22000 && wrist1.empty(); sleepMs(20)) wrist1 = wristWindows(win1);
    check(!wrist1.empty(), "classifier 1 scores a window of the wrist trial: the first wrist window scored in the guest",
          wrist1.empty() ? "none in 22 s" : "source index " + num(static_cast<long>(wrist1[0].source)) + ", class " +
                                                num(wrist1[0].cls) + ", sent as gesture " + num(wrist1[0].gesture));
    if (wrist1.empty()) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    // Before it: hand-close windows sent as gesture 2.
    long closeAs2 = 0, closeAll = 0;
    for (const WinLine& w : readWindows(win1)) {
        if (w.kind != 'W' || w.flat || w.source < 2 * kReplaySegment || w.source >= kWristFrom) continue;
        ++closeAll;
        if (w.cls == 2 && w.gesture == 2) ++closeAs2;
    }
    check(closeAs2 >= 10, "before the wrist trial classifier 1 sent hand-close windows as gesture 2",
          num(closeAs2) + " of " + num(closeAll) + " window(s) of the hand-close trial are class 2, gesture 2");

    // The join before the wrist trial leaves four hops without a command, so the supervisor
    // has left ACTIVE by now and comes back with the first wrist commands. The control counts
    // from the moment the launcher's newest status line is ACTIVE again.
    sleepMs(50);
    long lastStatus = -1;
    std::string lastStatusLine;
    for (const std::uint64_t start = nowMs(); nowMs() - start < 3000; sleepMs(10)) {
        const std::vector<std::string> lines = readLines(log);
        lastStatus = -1;
        for (std::size_t i = 0; i < lines.size(); ++i)
            if (lines[i].find("  status run=") != std::string::npos) {
                lastStatus = static_cast<long>(i) + 1;
                lastStatusLine = lines[i];
            }
        if (lastStatus > 0 && lastStatusLine.find("run=Running runId=1 mode=ACTIVE") != std::string::npos) break;
    }
    const bool activeInTrial = lastStatusLine.find("run=Running runId=1 mode=ACTIVE") != std::string::npos;
    pthread_mutex_lock(&gCapturedLock);
    const std::size_t capturedFrom = gCaptured.size();
    pthread_mutex_unlock(&gCapturedLock);
    const std::size_t controlFrom = wristWindows(win1).size();
    check(activeInTrial, "inside the wrist trial the supervisor is ACTIVE in run 1",
          lineText(lastStatusLine) + "; " + num(static_cast<long>(controlFrom)) + " wrist window(s) of classifier 1 by then");
    if (!activeInTrial) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }

    // Control, before any kill.
    for (const std::uint64_t start = nowMs(); nowMs() - start < 3000; sleepMs(10)) {
        wrist1 = wristWindows(win1);
        if (static_cast<long>(wrist1.size()) >= static_cast<long>(controlFrom) + kControlWindows) break;
    }
    pthread_mutex_lock(&gCapturedLock);
    const std::string controlOut = gCaptured.substr(capturedFrom);
    pthread_mutex_unlock(&gCapturedLock);
    long control = 0, controlHeld = 0;
    for (std::size_t i = controlFrom; i < wrist1.size(); ++i) {
        ++control;
        if (wrist1[i].cls == 5 && wrist1[i].gesture == 2) ++controlHeld;
    }
    long wristAll1 = 0, wristHeld1 = 0;
    for (const WinLine& w : wrist1) {
        ++wristAll1;
        if (w.cls == 5 && w.gesture == 2) ++wristHeld1;
    }
    check(control >= kControlWindows && controlHeld == control,
          "control: at least 10 wrist windows of classifier 1 while ACTIVE, every one class 5 and sent as gesture 2",
          num(controlHeld) + " of " + num(control) + " in the control; " + num(wristHeld1) + " of " + num(wristAll1) +
              " wrist window(s) of classifier 1 so far are class 5 sent as gesture 2");
    long statusInControl = 0, statusAsWanted = 0;
    for (std::size_t at = 0; at < controlOut.size();) {
        std::size_t end = controlOut.find('\n', at);
        if (end == std::string::npos) break;  // a line still being written
        const std::string one = controlOut.substr(at, end - at);
        at = end + 1;
        if (one.compare(0, 8, "@status ") != 0) continue;
        ++statusInControl;
        if (one.find("\"runId\":1,\"run\":\"Running\"") != std::string::npos && one.find("\"mode\":\"ACTIVE\"") != std::string::npos &&
            one.find("\"target\":2,") != std::string::npos)
            ++statusAsWanted;
    }
    const long changedInControl = waitForLine(log, "  status run=", 0, &line, lastStatus);
    check(statusInControl >= 1 && statusAsWanted == statusInControl && changedInControl == -1,
          "control: every status line in that time is run 1 Running, ACTIVE, target 2 (the grip is kept through wrist extension)",
          num(statusAsWanted) + " of " + num(statusInControl) + " @status line(s)" +
              (changedInControl == -1 ? ", no status change in the launcher's log" : "; status changed: " + lineText(line)));

    // The kill, inside the wrist trial.
    const std::uint64_t killAt = wrist1.back().source;
    if (killAt >= kLatestKill) {
        check(false, "the kill comes no later than 2.5 s into the wrist trial",
              "classifier 1's newest window is at sample " + num(static_cast<long>(killAt - kWristFrom)) + " of the trial, limit 5120");
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    std::string spawnLine;
    waitForLine(log, "spawn classifier 1 pid ", 0, &spawnLine);
    const long clf1 = numberAfter(spawnLine, "spawn classifier 1 pid ");
    printf("scenario   -- kill request for classifier 1 of run 1, its newest window at sample %ld of the wrist trial\n",
           static_cast<long>(killAt - kWristFrom));
    expectFaultctl({"kill-classifier", "1", "1"}, "accepted", 0, "the launcher accepts the kill of classifier 1 in run 1");
    std::string endedLine, leftLine, spawn2Line, auth2Line, active2Line;
    const long ended = waitForLine(log, "classifier 1 pid " + num(clf1) + " ended (signal 9)", 1000, &endedLine, lastStatus);
    check(ended > 0, "the launcher reports the end of classifier 1", ended > 0 ? lineText(endedLine) : "no such line");
    const long left = waitForLine(log, "  status run=", 2000, &leftLine, ended, "mode=ACTIVE");
    check(left > 0 && leftLine.find("run=Running runId=1") != std::string::npos,
          "the supervisor leaves ACTIVE after the kill and run 1 stays Running (the mode it enters is printed, not required)",
          left > 0 ? lineText(leftLine) : "never left ACTIVE");
    const long spawn2 = waitForLine(log, "spawn classifier 2 pid ", 2000, &spawn2Line, ended);
    const long clf2 = numberAfter(spawn2Line, "spawn classifier 2 pid ");
    const long auth2 = waitForLine(log, "authorize producer: classifier 2 pid " + num(clf2) + ": ok", 1000, &auth2Line, spawn2);
    check(spawn2 > 0 && auth2 > 0 && clf2 > 0 && clf2 != clf1, "the launcher starts classifier 2 and authorizes it as the producer",
          auth2 > 0 ? lineText(auth2Line) : "spawn: " + lineText(spawn2Line));

    // Classifier 2's first window.
    WinLine first2;
    for (const std::uint64_t start = nowMs(); nowMs() - start < 3000 && first2.kind == 0; sleepMs(10))
        for (const WinLine& w : readWindows(win2))
            if (w.kind == 'W' && first2.kind == 0) first2 = w;
    const bool firstInTrial = first2.kind == 'W' && first2.source >= kWristFrom && first2.source < kWristTo;
    check(firstInTrial && first2.cls == 5 && first2.gesture == 0,
          "classifier 2's first window lies inside the wrist trial, is class 5 and is sent as gesture 0 (rest)",
          first2.kind != 'W' ? "no window in 3 s"
                             : "sample " + num(static_cast<long>(first2.source) - static_cast<long>(kWristFrom)) +
                                   " of the trial, class " + num(first2.cls) + ", sent as gesture " + num(first2.gesture));
    if (first2.kind == 'W')
        printf("scenario   info  launch-wrist-respawn classifier 2's first W line: hops %ld to %ld, source index %ld, class %ld, seq %ld, gesture %ld\n",
               static_cast<long>(first2.a), static_cast<long>(first2.lastHop), static_cast<long>(first2.source), first2.cls,
               first2.seq, first2.gesture);
    const long active2 = waitForLine(log, "mode=ACTIVE", 4000, &active2Line, auth2);
    check(active2 > 0 && active2Line.find("run=Running runId=1") != std::string::npos,
          "the supervisor is ACTIVE again in run 1 with classifier 2",
          active2 > 0 ? lineText(active2Line) : "not ACTIVE again in 4 s");

    // Let classifier 2 play the rest of the wrist trial: until its first window after it.
    bool pastTrial = false;
    for (const std::uint64_t start = nowMs(); nowMs() - start < 7000 && !pastTrial; sleepMs(20))
        for (const WinLine& w : readWindows(win2))
            if (w.kind == 'W' && (w.source >= kWristTo || w.source < kWristFrom)) pastTrial = true;
    check(pastTrial, "classifier 2 plays the wrist trial to its end", pastTrial ? "a window after the trial is in its record" : "none in 7 s");
    const std::vector<WinLine> wrist2 = wristWindows(win2);
    long wrist2AsRest = 0, wrist2Class5 = 0;
    for (const WinLine& w : wrist2) {
        if (w.cls == 5) ++wrist2Class5;
        if (w.cls == 5 && w.gesture == 0) ++wrist2AsRest;
    }
    check(!wrist2.empty() && wrist2AsRest == wrist2Class5 && wrist2Class5 >= 10,
          "every wrist window (class 5) of classifier 2 is sent as gesture 0",
          num(wrist2AsRest) + " of " + num(wrist2Class5) + " class 5 window(s); " + num(static_cast<long>(wrist2.size())) +
              " window(s) of the trial in all");

    printf("scenario   -- SIGTERM to the launcher: stop request\n");
    const std::uint64_t stopAt = nowMs();
    const int rc = finishLauncher(l, SIGTERM, 2000);
    check(rc == 0, "the launcher exits 0 within 2 s", "exit " + num(rc) + " after " + num(static_cast<long>(nowMs() - stopAt)) + " ms");
    for (int i = 0; i < 400 && emgPathExists(); ++i) sleepMs(5);
    check(!emgPathExists(), "/dev/emg is gone", emgPathExists() ? "still there" : "gone");

    // The whole log, now complete.
    long requests = 0, kills = 0, spawns = 0, classifierSpawns = 0, others = 0;
    for (const std::string& one : readLines(log)) {
        if (one.find("  request: ") != std::string::npos && one.find("request: stop") == std::string::npos) {
            ++requests;
            if (one.find("request: kill-classifier") != std::string::npos) ++kills;
        }
        if (one.find("  spawn ") != std::string::npos) ++spawns;
        if (one.find("  spawn classifier ") != std::string::npos) ++classifierSpawns;
        if (one.find("restart sent") != std::string::npos || one.find("runId=2") != std::string::npos ||
            one.find("run=Failed") != std::string::npos ||
            one.find("request: freeze") != std::string::npos || one.find("request: noise") != std::string::npos ||
            one.find("request: flatline") != std::string::npos || one.find("request: flood") != std::string::npos)
            ++others;
    }
    check(requests == 1 && kills == 1 && classifierSpawns == 2 && spawns == 5 && others == 0,
          "whole log: one request, the kill; two classifiers; no restart, no run 2, no failure, no sensor fault, no freeze",
          num(requests) + " request(s), " + num(kills) + " kill(s), " + num(classifierSpawns) + " classifier spawn(s) of " +
              num(spawns) + ", " + num(others) + " line(s) of the other kinds");

    // The step log: the grip before the wrist trial, and what became of it under classifier 2.
    const std::vector<StepLine> steps = readSteps(gOut + "/" + name);
    std::size_t replaced = steps.size();   // the session replacement that made classifier 2 the producer
    long runs = 0, replacements = 0;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].kind == -1) ++runs;
        if (steps[i].kind == 4) {
            ++replacements;
            replaced = i;   // the last one
        }
    }
    bool gripBefore = false;
    long forceBefore = -1, targetBefore = -1;
    for (std::size_t i = 0; i < replaced && i < steps.size(); ++i) {
        if (steps[i].kind == -1) continue;
        if (steps[i].mode == kActive && steps[i].target == 2 && steps[i].lastForce > static_cast<long>(p::holdThreshold)) gripBefore = true;
        forceBefore = steps[i].lastForce;
        targetBefore = steps[i].target;
    }
    check(runs == 1 && replacements == 2 && gripBefore,
          "step log: one run, two session replacements, and before the second the supervisor was ACTIVE with target 2 and a force above holdThreshold",
          num(runs) + " run(s), " + num(replacements) + " replacement(s); at the second: target " + num(targetBefore) + ", force " +
              num(forceBefore) + " (holdThreshold " + num(static_cast<long>(p::holdThreshold)) + ")");

    // Release, recorded. Commands of classifier 2 are the command inputs after the replacement.
    long commands = 0, commandsAtChange = -1, seqAtChange = -1, targetAfter = targetBefore, forceAfter = -1, lowest = -1;
    unsigned long long replacedUs = replaced < steps.size() ? steps[replaced].timeUs : 0, changeUs = 0, belowUs = 0;
    long commandsAtBelow = -1;
    for (std::size_t i = replaced + 1; i < steps.size(); ++i) {
        const StepLine& t = steps[i];
        if (t.kind == -1) continue;
        if (t.kind == 1) ++commands;
        if (commandsAtChange < 0 && t.target != targetBefore) {
            commandsAtChange = commands;
            seqAtChange = t.kind == 1 ? t.a : -1;
            targetAfter = t.target;
            changeUs = t.timeUs;
        }
        if (commandsAtBelow < 0 && t.lastForce <= static_cast<long>(p::holdThreshold)) {
            commandsAtBelow = commands;
            belowUs = t.timeUs;
        }
        if (lowest < 0 || t.lastForce < lowest) lowest = t.lastForce;
        forceAfter = t.lastForce;
    }
    // Was the command that changed the target one of classifier 2's wrist windows?
    std::string changedOn = "";
    if (seqAtChange > 0) {
        for (const WinLine& w : readWindows(win2))
            if (w.kind == 'W' && w.seq == seqAtChange)
                changedOn = std::string(w.source >= kWristFrom && w.source < kWristTo ? ", a window of the wrist trial" : ", a window after the wrist trial") +
                            " (source index " + num(static_cast<long>(w.source)) + ", class " + num(w.cls) + ", sent as gesture " + num(w.gesture) + ")";
    }
    if (commandsAtChange < 0) {
        printf("scenario   info  launch-wrist-respawn release: the target did not change after classifier 2 became the producer: still %ld"
               " after %ld command(s); force at the end %ld, lowest %ld (holdThreshold %ld)\n",
               targetBefore, commands, forceAfter, lowest, static_cast<long>(p::holdThreshold));
    } else {
        printf("scenario   info  launch-wrist-respawn release: target %ld -> %ld at command %ld of classifier 2 (seq %ld%s), %ld ms after"
               " classifier 2 became the producer; force %s; force at the end %ld, lowest %ld (holdThreshold %ld; supervisor's"
               " stamps, QEMU guest times)\n",
               targetBefore, targetAfter, commandsAtChange, seqAtChange, changedOn.c_str(),
               static_cast<long>((changeUs - replacedUs) / 1000ull),
               commandsAtBelow < 0 ? "never at or below holdThreshold"
                                   : ("at or below holdThreshold after " + num(commandsAtBelow) + " command(s), " +
                                      num(static_cast<long>((belowUs - replacedUs) / 1000ull)) + " ms after")
                                         .c_str(),
               forceAfter, lowest, static_cast<long>(p::holdThreshold));
    }
    const bool toRest = commandsAtChange >= 0 && targetAfter == 0;
    check(!toRest || commandsAtChange >= static_cast<long>(p::releaseStreak),
          "if the target changed to rest, classifier 2 had at least releaseStreak commands answered before (a target that did not change is no failure)",
          toRest ? "changed to rest at command " + num(commandsAtChange) + " of classifier 2, releaseStreak " +
                       num(static_cast<long>(p::releaseStreak))
                 : (commandsAtChange < 0 ? std::string("the target did not change") : "the target changed to " + num(targetAfter) + ", not to rest"));
}

// A launcher killed with SIGKILL leaves its four children running. The next launcher, given
// the same record of started children (-k), ends exactly those four before it starts its own
// pipeline, and that pipeline reaches ACTIVE. Launcher A's files are <name>-a.*, B's <name>.*.
void launchOrphanCleanup() {
    const std::string name = "launch-orphan-cleanup";
    const std::string record = gOut + "/" + name + ".children";
    const char* const labels[4] = {"supervisor", "hand-sim", "emg-resmgr", "classifier 1"};
    std::string line;

    Launched a;
    startLauncher(a, name + "-a", {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name + "-a", "-s", "-k", record});
    const long activeA = waitForLine(a.logFile, "mode=ACTIVE", 8000, &line);
    check(activeA > 0, "the first launcher's pipeline reaches ACTIVE", activeA > 0 ? lineText(line) : "no such line");
    long pids[4] = {-1, -1, -1, -1};
    bool havePids = true;
    std::string pidText;
    for (int i = 0; i < 4; ++i) {
        const std::string key = std::string("spawn ") + labels[i] + " pid ";
        if (waitForLine(a.logFile, key, 0, &line) > 0) pids[i] = numberAfter(line, key);
        havePids = havePids && pids[i] > 1;
        pidText += (i == 0 ? "" : ", ") + std::string(labels[i]) + " " + num(pids[i]);
    }
    if (activeA < 0 || !havePids) {
        check(false, "the four pids are in the first launcher's spawn lines", pidText);
        finishLauncher(a, SIGTERM, 3000);
        return;
    }
    const std::vector<std::string> recordA = readLines(record);
    check(recordA.size() == 5 && recordA[0] == "steadyhand-children 1" && waitForLine(record, "gone", 0) == -1,
          "the record lists the four children: header and four lines", num(static_cast<long>(recordA.size())) + " line(s)");

    printf("scenario   -- SIGKILL to the first launcher (pid %d)\n", static_cast<int>(a.pid));
    kill(a.pid, SIGKILL);
    const int rcA = waitExit(a.pid, 1000);
    sleepMs(300);
    int alive = 0;
    for (const long pid : pids) alive += kill(static_cast<pid_t>(pid), 0) == 0 ? 1 : 0;
    check(rcA == 128 + SIGKILL && alive == 4, "the four processes outlive the killed launcher",
          "launcher ended with " + num(rcA) + "; " + num(alive) + " of 4 alive 300 ms later: " + pidText);
    std::string said;
    const int noLauncher = faultctl({"restart", "1"}, said);
    check(noLauncher == 3, "faultctl finds no launcher: nobody can be asked for a restart", said + ", exit " + num(noLauncher));

    printf("scenario   -- a second launcher with the same record\n");
    Launched b;
    startLauncher(b, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s", "-k", record});
    const std::string& log = b.logFile;
    std::string activeLine, spawnLine, listedLine;
    const long activeB = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 10000, &activeLine);
    const long firstSpawn = waitForLine(log, "  spawn ", 0, &spawnLine);
    const long listed = waitForLine(log, "orphan: record " + record + ": 4 listed", 0, &listedLine);
    int ended = 0;
    long lastEnded = -1;
    std::string endedText;
    for (int i = 0; i < 4; ++i) {
        const long at = waitForLine(log, std::string("orphan ") + labels[i] + " pid " + num(pids[i]) + ": ended", 0, &line);
        if (at > 0 && firstSpawn > 0 && at < firstSpawn) ++ended;
        if (at > lastEnded) lastEnded = at;
        endedText += (i == 0 ? "" : "; ") + (at > 0 ? lineText(line) : std::string(labels[i]) + ": no such line");
    }
    check(listed > 0 && ended == 4, "the second launcher ends each recorded process before it starts its own",
          endedText + "; first spawn on line " + num(firstSpawn));
    const long supEnded = waitForLine(log, "orphan supervisor pid " + num(pids[0]) + ": ended", 0);
    check(supEnded > 0 && supEnded == lastEnded, "the orphaned supervisor is ended last, after the three senders",
          "supervisor on line " + num(supEnded) + ", last of the four on line " + num(lastEnded));
    alive = 0;
    for (const long pid : pids) alive += kill(static_cast<pid_t>(pid), 0) == 0 ? 1 : 0;
    check(alive == 0, "none of the first launcher's four pids answers any more", num(alive) + " of 4 alive");
    check(activeB > 0, "the second pipeline reaches ACTIVE", activeB > 0 ? lineText(activeLine) : "not ACTIVE in run 1 in 10 s");
    if (listed > 0 && firstSpawn > 0) {
        printf("scenario   info  launch-orphan-cleanup: second launcher's start -> record read %ld ms -> its first spawn %ld ms"
               " (launcher's stamps; QEMU guest times)\n",
               stampMs(listedLine), stampMs(spawnLine));
    }
    // If the cleanup did not happen: end the first launcher's children here, so that the next
    // scenario starts clean. The checks above have already failed in that case.
    for (const long pid : pids)
        if (kill(static_cast<pid_t>(pid), 0) == 0) kill(static_cast<pid_t>(pid), SIGKILL);
    pthread_join(a.reader, nullptr);   // ends with the last process that held A's pipe
    close(a.readFd);

    const std::vector<std::string> recordB = readLines(record);
    bool ownOnly = recordB.size() == 5;
    for (const long pid : pids)
        for (const std::string& r : recordB) ownOnly = ownOnly && r.find(" " + num(pid) + " ") == std::string::npos;
    check(ownOnly, "the record now lists the second launcher's four children and none of the first's",
          num(static_cast<long>(recordB.size())) + " line(s)");
    sleepMs(300);

    printf("scenario   -- SIGTERM to the second launcher: stop request\n");
    const int rc = finishLauncher(b, SIGTERM, 2000);
    check(rc == 0, "the second launcher exits 0 within 2 s", "exit " + num(rc));
    for (int i = 0; i < 400 && emgPathExists(); ++i) sleepMs(5);
    check(!emgPathExists(), "/dev/emg is gone", emgPathExists() ? "still there" : "gone");
    const std::vector<std::string> recordEnd = readLines(record);
    check(recordEnd.size() == 1 && recordEnd[0] == "steadyhand-children 1", "after the stop the record is its header line only",
          num(static_cast<long>(recordEnd.size())) + " line(s)" + (recordEnd.empty() ? "" : ", first: " + recordEnd[0]));
    long spawns = 0;
    for (const std::string& l : readLines(log))
        if (l.find("  spawn ") != std::string::npos) ++spawns;
    check(spawns == 4, "four spawns in the second launcher's log", num(spawns) + " spawn line(s)");
}

// What expiredAfterGap() (further down, with the records it reads) found.
struct ExpiredSeen {
    bool shown = false;               // one old window, answered Expired, one rejected line in the step log
    long seq = -1, ageUs = -1;        // the command and its window's age at the send
    unsigned long long rejectedNs = 0;   // the stamp of the step log's rejected line, CLOCK_MONOTONIC
};
ExpiredSeen expiredAfterGap(const std::string& name, int classifiers, long gapMs, const char* gap);

// The real pipeline under the launcher: classifier 1 is frozen on request (stopped by the
// launcher, continued by the launcher 1000 ms later). The supervisor leaves ACTIVE by its
// deadline while run 1 goes on, and is ACTIVE again with the same classifier process: no end,
// no second classifier, no second authorization. Then two freezes that end without a continue:
// a kill request during a freeze of classifier 1 (classifier 2 follows as always), and a stop
// request during a freeze of classifier 2.
void launchFreezeRecover() {
    const std::string name = "launch-freeze-recover";
    const long kFreezeMs = 1000;         // the launcher's default (-z is not given)
    const long kContinueMarginMs = 150;  // the launcher's 10 ms loop and its status request, in a QEMU guest
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"});
    const std::string& log = l.logFile;
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0, "the pipeline the launcher started reaches ACTIVE", active1 > 0 ? lineText(line) : "no such line");
    std::string spawnLine;
    waitForLine(log, "spawn classifier 1 pid ", 0, &spawnLine);
    const long clf1 = numberAfter(spawnLine, "spawn classifier 1 pid ");
    if (active1 < 0 || clf1 <= 0) {
        check(false, "classifier 1's pid is in the launcher's log", spawnLine);
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    const bool timeSaid = waitForLine(log, "classifier freeze " + num(kFreezeMs) + " ms", 0, &line) > 0;
    check(timeSaid, "the launcher's start line gives the freeze time", timeSaid ? lineText(line) : "no such line");
    const std::string who1 = "classifier 1 pid " + num(clf1);

    printf("scenario   -- 500 ms later: freeze requests for run 1\n");
    sleepMs(500);
    expectFaultctl({"freeze-classifier", "1", "2"}, "rejected: not the current classifier", 1,
                   "a freeze that names classifier 2 is rejected: classifier 1 is the current one");
    expectFaultctl({"freeze-classifier", "1", "1"}, "accepted", 0, "the launcher accepts the freeze of classifier 1 in run 1");
    expectFaultctl({"freeze-classifier", "1", "1"}, "rejected: already frozen", 1, "a second freeze at once is rejected");

    std::string askedLine, stopLine, contLine, leftLine, backLine;
    const long asked = waitForLine(log, "request: freeze-classifier run 1 classifier 1 from pid ", 1000, &askedLine, active1, "rejected");
    const long stopped = waitForLine(log, "freeze " + who1 + ": SIGSTOP sent", 1000, &stopLine, asked);
    check(asked > 0 && askedLine.find(": accepted") != std::string::npos && stopped > asked,
          "the launcher's log has the request with its outcome, then the stop of classifier 1 with the pid of its spawn line",
          stopped > 0 ? lineText(askedLine) + "; " + lineText(stopLine) : "no such lines");
    const long cont = waitForLine(log, "continue " + who1 + ": SIGCONT sent", kFreezeMs + 1500, &contLine, stopped);
    const long frozenFor = cont > 0 && stopped > 0 ? stampMs(contLine) - stampMs(stopLine) : -1;
    check(cont > 0 && frozenFor >= kFreezeMs && frozenFor <= kFreezeMs + kContinueMarginMs,
          "the launcher itself continues classifier 1, same pid, 1000 ms to 1150 ms after the stop",
          cont > 0 ? lineText(contLine) + ", " + num(frozenFor) + " ms after the stop (launcher's stamps)" : "no continue line");

    const long left = waitForLine(log, "status ", 0, &leftLine, stopped, "mode=ACTIVE");
    check(left > stopped && cont > 0 && left < cont && leftLine.find("run=Running runId=1") != std::string::npos,
          "between stop and continue the supervisor leaves ACTIVE by its deadline, and run 1 goes on",
          left > 0 ? lineText(leftLine) : "no status line without ACTIVE after the stop");
    const long back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &backLine, cont);
    check(back > 0, "after the continue the supervisor is ACTIVE again in run 1", back > 0 ? lineText(backLine) : "not ACTIVE again in 4 s");
    if (left > 0 && cont > 0 && back > 0) {
        printf("scenario   info  launch-freeze-recover: stop -> fallback seen %ld ms; continue -> ACTIVE again %ld ms"
               " (launcher's stamps, 10 ms loop; QEMU guest times)\n",
               stampMs(leftLine) - stampMs(stopLine), stampMs(backLine) - stampMs(contLine));
    }
    long authorized = 0;
    for (const std::string& one : readLines(log))
        if (one.find("authorize producer: ") != std::string::npos) ++authorized;
    const bool ended1 = waitForLine(log, who1 + " ended", 0) > 0;
    const bool second = waitForLine(log, "spawn classifier 2", 0) > 0;
    check(!ended1 && !second && authorized == 1 && kill(static_cast<pid_t>(clf1), 0) == 0,
          "it is the same classifier: no end of classifier 1, no classifier 2, one producer authorization, the pid is alive",
          std::string(ended1 ? "classifier 1 ended" : "not ended") + (second ? ", classifier 2 spawned" : ", no classifier 2") + ", " +
              num(authorized) + " authorization(s)");

    // A freeze that ends with the classifier: no continue for the dead pid.
    printf("scenario   -- 300 ms later: freeze classifier 1 again, and 200 ms into it a kill request\n");
    sleepMs(300);
    expectFaultctl({"freeze-classifier", "1", "1"}, "accepted", 0, "after the continue a freeze of classifier 1 is accepted again");
    const std::uint64_t secondFreezeAt = nowMs();
    std::string stop2Line, endedLine, spawn2Line, auth2Line, active2Line;
    const long stopped2 = waitForLine(log, "freeze " + who1 + ": SIGSTOP sent", 1000, &stop2Line, back);
    sleepMs(200);
    expectFaultctl({"kill-classifier", "1", "1"}, "accepted", 0, "a kill of the frozen classifier 1 is accepted");
    const long ended = waitForLine(log, who1 + " ended (signal 9)", 1000, &endedLine, stopped2);
    check(stopped2 > 0 && ended > 0, "the stopped classifier 1 ends by the kill", ended > 0 ? lineText(endedLine) : "no such line");
    const long spawn2 = waitForLine(log, "spawn classifier 2 pid ", 2000, &spawn2Line, ended);
    const long clf2 = numberAfter(spawn2Line, "spawn classifier 2 pid ");
    const std::string who2 = "classifier 2 pid " + num(clf2);
    const long auth2 = waitForLine(log, "authorize producer: " + who2 + ": ok", 1000, &auth2Line, spawn2);
    const long active2 = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &active2Line, auth2);
    check(spawn2 > 0 && auth2 > 0 && clf2 > 0 && clf2 != clf1 && active2 > 0,
          "the launcher starts and authorizes classifier 2, and run 1 is ACTIVE with it",
          active2 > 0 ? lineText(auth2Line) + "; " + lineText(active2Line) : "spawn: " + lineText(spawn2Line));
    if (clf2 <= 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    // Until the second freeze's time is well over, whatever the lines above took.
    while (nowMs() < secondFreezeAt + static_cast<std::uint64_t>(kFreezeMs + 400)) sleepMs(10);
    long continues = 0;
    for (const std::string& one : readLines(log))
        if (one.find("  continue ") != std::string::npos) ++continues;
    check(continues == 1 && kill(static_cast<pid_t>(clf2), 0) == 0 && waitForLine(log, who2 + " ended", 0) == -1,
          "no continue was sent for the dead classifier 1 (one continue line in the whole log), and classifier 2 runs on",
          num(continues) + " continue line(s), " + num(static_cast<long>(nowMs() - secondFreezeAt)) + " ms after the second freeze");

    // A freeze that ends with a stop request: the stopped classifier is collected like the others.
    expectFaultctl({"freeze-classifier", "1", "1"}, "rejected: not the current classifier", 1, "a freeze that names classifier 1 is rejected now");
    expectFaultctl({"freeze-classifier", "1", "2"}, "accepted", 0, "the launcher accepts the freeze of classifier 2");
    std::string stop3Line;
    const long stopped3 = waitForLine(log, "freeze " + who2 + ": SIGSTOP sent", 1000, &stop3Line, active2);
    check(stopped3 > 0, "the launcher's log has the stop of classifier 2", stopped3 > 0 ? lineText(stop3Line) : "no such line");
    sleepMs(100);
    printf("scenario   -- SIGTERM to the launcher while classifier 2 is frozen: stop request\n");
    const std::uint64_t stopAt = nowMs();
    const int rc = finishLauncher(l, SIGTERM, 2000);
    check(rc == 0, "the launcher exits 0 within 2 s", "exit " + num(rc) + " after " + num(static_cast<long>(nowMs() - stopAt)) + " ms");
    for (int i = 0; i < 400 && emgPathExists(); ++i) sleepMs(5);
    check(!emgPathExists(), "/dev/emg is gone", emgPathExists() ? "still there" : "gone");

    // The whole log, now complete.
    long spawns = 0, freezes = 0, runs2 = 0, restarts = 0;
    continues = 0;
    std::string collected;
    for (const std::string& one : readLines(log)) {
        if (one.find("  spawn ") != std::string::npos) ++spawns;
        if (one.find("  freeze ") != std::string::npos) ++freezes;
        if (one.find("  continue ") != std::string::npos) ++continues;
        if (one.find("runId=2") != std::string::npos) ++runs2;
        if (one.find("restart sent") != std::string::npos) ++restarts;
        if (one.find("stop " + who2 + ": ") != std::string::npos) collected = one;
    }
    const bool gone2 = kill(static_cast<pid_t>(clf2), 0) == -1 && errno == ESRCH;
    const long collectedAfter = collected.empty() || stopped3 <= 0 ? -1 : stampMs(collected) - stampMs(stop3Line);
    check(collected.find(": ended") != std::string::npos && gone2 && collectedAfter >= 0 && collectedAfter < kFreezeMs,
          "the stopped classifier 2 was ended and collected by the stop, before its freeze time was over; its pid is gone",
          collected.empty() ? "no stop line" : lineText(collected) + ", " + num(collectedAfter) + " ms after its freeze");
    check(freezes == 3 && continues == 1 && spawns == 5 && runs2 == 0 && restarts == 0,
          "whole log: three stops, one continue, five spawns (two classifiers), no restart and no run 2",
          num(freezes) + " freeze line(s), " + num(continues) + " continue line(s), " + num(spawns) + " spawn line(s)");

    // The supervisor's step log: one run. Under classifier 1's session (the first replacement,
    // input kind 4) it was ACTIVE, then not, then ACTIVE again; classifier 2 brings the second.
    const std::vector<TraceLine> trace = readTrace(gOut + "/" + name + ".trace");
    long runs = 0, replacements = 0;
    int phase = 0;   // 1: ACTIVE; 2: then not ACTIVE; 3: then ACTIVE again
    for (const TraceLine& t : trace) {
        if (t.kind == -1) {
            ++runs;
            continue;
        }
        if (t.kind == 4) {
            ++replacements;
            continue;
        }
        if (replacements != 1) continue;
        const bool active = t.mode == kActive;
        if ((phase == 0 && active) || (phase == 1 && !active) || (phase == 2 && active)) ++phase;
    }
    check(runs == 1 && replacements == 2 && phase == 3,
          "step log: one run; with classifier 1's session it was ACTIVE, not ACTIVE and ACTIVE again; two session replacements in all",
          num(runs) + " run(s), " + num(replacements) + " session replacement(s), phase " + num(phase) + " of 3");

    // The window classifier 1 held through its first freeze: the command it sent from it after
    // the continue. (The second freeze ended with the kill, the third with the stop.)
    expiredAfterGap(name, 2, kFreezeMs, "the freeze");
}

// Sensor faults through the launcher on the real pipeline. Flatline: the classifier calls the
// signal invalid and sends nothing, the supervisor leaves ACTIVE by its deadline, run 1 goes on,
// and after the fault it is ACTIVE again with the same classifier. Noise: emg-resmgr names its
// hops; what the classifier sends and the supervisor does under it is printed, not required,
// except that afterwards the current run is ACTIVE.
void launchSensorFaults() {
    const std::string name = "launch-sensor-faults";
    const long kFaultMs = 2000;   // 40 hops
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"}, true);
    const std::string& log = l.logFile;
    const std::string windowsFile = gOut + "/" + name + ".producer.1.windows";
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0, "the pipeline the launcher started reaches ACTIVE", active1 > 0 ? lineText(line) : "no such line");
    if (active1 < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    const bool lengthSaid = waitForLine(log, "sensor fault 40 hops, counted as running for 2500 ms", 0, &line) > 0;
    check(lengthSaid, "the launcher's start line gives the sensor fault's length", lengthSaid ? lineText(line) : "no such line");

    printf("scenario   -- 500 ms later: flatline requests\n");
    sleepMs(500);
    expectFaultctl({"flatline", "2"}, "rejected: not the current run", 1, "a flatline that names run 2 is rejected");
    expectFaultctl({"flatline", "1"}, "accepted", 0, "the launcher accepts the flatline in run 1");
    const std::uint64_t flatAcceptedAt = nowMs();   // after the launcher's own time of acceptance
    expectFaultctl({"noise", "1"}, "rejected: sensor fault active", 1, "noise at once is rejected: one sensor fault at a time");

    std::string askedLine, setLine, leftLine, backLine;
    const long asked = waitForLine(log, "request: flatline run 1 from pid ", 1000, &askedLine, active1, "rejected");
    const long set = waitForLine(log, "sensor fault flatline: hops ", 1000, &setLine, asked);
    const long a = numberAfter(setLine, "hops "), b = numberAfter(setLine, " to ");
    check(asked > 0 && askedLine.find(": accepted") != std::string::npos && set > asked && a > 0 && b - a == 39,
          "the launcher's log has the request with its outcome, then the 40 hops emg-resmgr named",
          set > 0 ? lineText(askedLine) + "; " + lineText(setLine) : "no such lines");
    if (set < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }

    const long left = waitForLine(log, "status ", kFaultMs, &leftLine, set, "mode=ACTIVE");
    check(left > set && leftLine.find("run=Running runId=1") != std::string::npos,
          "the supervisor leaves ACTIVE by its deadline, and run 1 goes on",
          left > 0 ? lineText(leftLine) : "no status line without ACTIVE after the fault was set");
    const long back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", kFaultMs + 4000, &backLine, left > 0 ? left : set);
    check(back > 0 && stampMs(backLine) - stampMs(setLine) >= kFaultMs - 200,
          "after the fault the supervisor is ACTIVE again in run 1, and not before the flat hops are over",
          back > 0 ? lineText(backLine) + ", " + num(stampMs(backLine) - stampMs(setLine)) + " ms after the fault was set" : "not ACTIVE again in 6 s");
    if (left > 0 && back > 0) {
        printf("scenario   info  launch-sensor-faults: flatline set -> fallback seen %ld ms; fault end -> ACTIVE again about %ld ms"
               " (end taken as set + 2000 ms; launcher's stamps, 10 ms loop; QEMU guest times)\n",
               stampMs(leftLine) - stampMs(setLine), stampMs(backLine) - stampMs(setLine) - kFaultMs);
    }

    // The classifier's own words (its stderr) and its window record.
    pthread_mutex_lock(&gCapturedLock);
    const std::string captured = gCaptured;
    pthread_mutex_unlock(&gCapturedLock);
    const std::string invalidKey = "signal invalid: every channel constant over the whole window; nothing sent at hop ";
    const std::string validKey = "signal no longer flat at hop ";
    const long invalidAt = numberAfter(captured, invalidKey), validAt = numberAfter(captured, validKey);
    check(invalidAt >= a + 3 && invalidAt <= b && validAt > b && validAt <= b + 4,
          "the classifier says the signal is invalid from the first all-flat window, and no longer flat after the fault",
          "invalid at hop " + num(invalidAt) + ", no longer flat at hop " + num(validAt) + "; fault hops " + num(a) + " to " + num(b));
    {
        long flat = 0, flatOutside = 0, sentInside = 0;
        for (const WinLine& w : readWindows(windowsFile)) {
            if (w.kind != 'W') continue;
            const bool in = static_cast<long>(w.a) >= a && static_cast<long>(w.lastHop) <= b;
            if (w.flat) ++flat;
            if (w.flat && !in) ++flatOutside;
            if (!w.flat && in) ++sentInside;
        }
        check(flat >= 30 && flat <= 37 && flatOutside == 0 && sentInside == 0,
              "window record: every window wholly inside the fault is flat with nothing sent, and no other window is",
              num(flat) + " flat window(s), " + num(flatOutside) + " outside the fault, " + num(sentInside) + " sent inside it");
    }
    bool ended1 = false;
    for (const std::string& one : readLines(log))
        if (one.find("classifier 1 pid ") != std::string::npos && one.find(" ended") != std::string::npos) ended1 = true;
    const bool second = waitForLine(log, "spawn classifier 2", 0) > 0;
    check(!ended1 && !second, "it is the same classifier: no end of classifier 1, no classifier 2",
          std::string(ended1 ? "classifier 1 ended" : "not ended") + (second ? ", classifier 2 spawned" : ", no classifier 2"));

    // Noise, once the launcher no longer counts the flatline as running.
    std::string noiseAsked, noiseSet, lastStatus;
    sleepUntil(flatAcceptedAt + 2600);
    printf("scenario   -- 2600 ms after the flatline was accepted: noise request\n");
    expectFaultctl({"noise", "1"}, "accepted", 0, "after the counted time the launcher accepts noise in run 1");
    const long asked2 = waitForLine(log, "request: noise run 1 from pid ", 1000, &noiseAsked, back > 0 ? back : set, "rejected");
    const long set2 = waitForLine(log, "sensor fault noise: hops ", 1000, &noiseSet, asked2);
    const long c = numberAfter(noiseSet, "hops "), d = numberAfter(noiseSet, " to ");
    check(asked2 > 0 && set2 > asked2 && d - c == 39 && c >= b + 8,
          "the launcher's log has the noise request and the 40 hops emg-resmgr named, after the flatline left the ring",
          set2 > 0 ? lineText(noiseAsked) + "; " + lineText(noiseSet) : "no such lines (a refusal would be a `refused` line)");
    sleepMs(kFaultMs + 300);
    // What the supervisor did under the noise: recorded, not required.
    std::string seen;
    long changes = 0, lastStatusAt = 0;
    {
        const std::vector<std::string> lines = readLines(log);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].find("  status ") == std::string::npos) continue;
            lastStatus = lines[i];
            lastStatusAt = static_cast<long>(i) + 1;
            if (set2 <= 0 || static_cast<long>(i) < set2) continue;
            ++changes;
            seen += (seen.empty() ? "" : "; ") + num(stampMs(lines[i]) - stampMs(noiseSet)) + " ms: " + lineText(lines[i]);
        }
    }
    printf("scenario   info  launch-sensor-faults: under noise (hops %ld to %ld) and 300 ms after: %ld status change(s)%s%s\n", c, d,
           changes, changes == 0 ? ": run 1 Running and ACTIVE throughout" : ": ", seen.c_str());
    {
        long sent = 0, flat = 0, perClass[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        for (const WinLine& w : readWindows(windowsFile)) {
            if (w.kind != 'W' || static_cast<long>(w.lastHop) < c || static_cast<long>(w.a) > d) continue;
            if (w.flat) ++flat;
            else {
                ++sent;
                if (w.cls >= 0 && w.cls < 8) ++perClass[w.cls];
            }
        }
        std::string classes;
        for (int i = 0; i < 6; ++i) classes += " " + num(i) + "=" + num(perClass[i]);
        printf("scenario   info  launch-sensor-faults: windows that hold a noise hop: %ld sent, %ld flat; sent by class:%s\n", sent, flat,
               classes.c_str());
    }
    // The newest status line says it, or one within 4 s does (a recovery still under way).
    const std::string activeKey = "run=Running runId=1 mode=ACTIVE";
    const bool activeNow = lastStatus.find(activeKey) != std::string::npos || waitForLine(log, activeKey, 4000, &lastStatus, lastStatusAt) > 0;
    check(set2 > 0 && activeNow, "after the noise run 1 is Running and ACTIVE", lineText(lastStatus));

    printf("scenario   -- SIGTERM to the launcher: stop request\n");
    const int rc = finishLauncher(l, SIGTERM, 2000);
    check(rc == 0, "the launcher exits 0 within 2 s", "exit " + num(rc));
    for (int i = 0; i < 400 && emgPathExists(); ++i) sleepMs(5);
    check(!emgPathExists(), "/dev/emg is gone", emgPathExists() ? "still there" : "gone");

    long spawns = 0, faultLines = 0, refused = 0, runs2 = 0, restarts = 0, kills = 0;
    for (const std::string& one : readLines(log)) {
        if (one.find("  spawn ") != std::string::npos) ++spawns;
        if (one.find("  sensor fault ") != std::string::npos && one.find(": hops ") != std::string::npos) ++faultLines;
        if (one.find("  sensor fault ") != std::string::npos && one.find(": refused") != std::string::npos) ++refused;
        if (one.find("runId=2") != std::string::npos) ++runs2;
        if (one.find("restart sent") != std::string::npos) ++restarts;
        if (one.find("  kill ") != std::string::npos || one.find("  freeze ") != std::string::npos) ++kills;
    }
    check(faultLines == 2 && refused == 0 && spawns == 4 && runs2 == 0 && restarts == 0 && kills == 0,
          "whole log: two sensor faults passed on, none refused, four spawns (one classifier), no restart, no run 2, no kill or freeze",
          num(faultLines) + " sensor fault line(s), " + num(refused) + " refused, " + num(spawns) + " spawn line(s)");
}

// What a reader's -F options got (fixtures/emg_reader.cpp, <file>.hops.fault).
struct FaultLine {
    long after = 0, mode = 0;
    bool set = false;
    unsigned long long firstHop = 0, lastHop = 0;
    int refusedWith = 0;
};

std::vector<FaultLine> readFaults(const std::string& hopsFile) {
    std::vector<FaultLine> out;
    for (const std::string& line : readLines(hopsFile + ".fault")) {
        FaultLine f;
        if (sscanf(line.c_str(), "F %ld %ld set %llu %llu", &f.after, &f.mode, &f.firstHop, &f.lastHop) == 4) f.set = true;
        else if (sscanf(line.c_str(), "F %ld %ld refused %d", &f.after, &f.mode, &f.refusedWith) != 3) continue;
        out.push_back(f);
    }
    return out;
}

// The stream under both sensor faults, without the launcher: a reader sets a flatline, then,
// once that one has left the ring, noise. Exactly the hops emg-resmgr named carry each fault,
// each by its rule, and every other hop is the file's. A second reader's fault during the
// first is refused as busy.
void emgFault() {
    startResmgr("emg-fault");
    printf("scenario   -- a reader takes 110 hops; after 5 it sets a flatline, after 60 noise (40 hops each)\n");
    std::string file, file2;
    const pid_t reader = startReader({"-c", "110", "-F", "5:2", "-F", "60:1"}, &file);
    sleepMs(1000);
    printf("scenario   -- 1000 ms later, inside the flatline: a second reader asks for noise after its first hop\n");
    const pid_t reader2 = startReader({"-c", "3", "-F", "1:1"}, &file2);
    const int rc2 = waitExit(reader2, 3000);
    const std::vector<FaultLine> f2 = readFaults(file2);
    check(rc2 == 0 && f2.size() == 1 && !f2[0].set && f2[0].refusedWith == EBUSY,
          "a second fault while the first is on is refused: EBUSY",
          f2.size() == 1 ? (f2[0].set ? std::string("set") : "refused, errno " + num(f2[0].refusedWith) + " (" + strerror(f2[0].refusedWith) + ")")
                         : num(static_cast<long>(f2.size())) + " fault line(s), exit " + num(rc2));
    const int rc = waitExit(reader, 8000);
    const Hops h = readHops(file);
    const std::vector<FaultLine> f = readFaults(file);
    check(rc == 0 && h.info && h.hops.size() == 110, "the reader got 110 hops and the info reply", "exit " + num(rc) + ", " + hopRange(h));
    const bool both = f.size() == 2 && f[0].set && f[1].set && f[0].mode == 2 && f[1].mode == 1;
    check(both && f[0].lastHop - f[0].firstHop == 39 && f[1].lastHop - f[1].firstHop == 39 && f[1].firstHop >= f[0].lastHop + 8,
          "both faults were set: 40 hops each, the second after the first left the ring of 8",
          both ? "flatline hops " + num(static_cast<long>(f[0].firstHop)) + " to " + num(static_cast<long>(f[0].lastHop)) + ", noise hops " +
                     num(static_cast<long>(f[1].firstHop)) + " to " + num(static_cast<long>(f[1].lastHop))
               : num(static_cast<long>(f.size())) + " fault line(s)");
    if (both && h.hops.size() == 110) {
        long flat = 0, noise = 0, asFile = 0, none = 0, misplaced = 0;
        bool numbersContinue = true;
        for (std::size_t i = 0; i < h.hops.size(); ++i) {
            const HopLine& l = h.hops[i];
            if (i > 0 && l.hop != h.hops[i - 1].hop + 1) numbersContinue = false;
            const int want = l.hop >= f[0].firstHop && l.hop <= f[0].lastHop ? 2 : l.hop >= f[1].firstHop && l.hop <= f[1].lastHop ? 3 : 1;
            if (l.dataOk != want) ++misplaced;
            ++(l.dataOk == 1 ? asFile : l.dataOk == 2 ? flat : l.dataOk == 3 ? noise : none);
        }
        const std::string counts = num(flat) + " flat, " + num(noise) + " noise, " + num(asFile) + " as the file, " + num(none) +
                                   " none of the three, " + num(misplaced) + " not where expected";
        check(flat == 40 && misplaced == 0 && none == 0,
              "exactly the 40 hops emg-resmgr named are flat: every frame is the first frame of the fault's first hop", counts);
        check(noise == 40 && misplaced == 0, "exactly the 40 hops it named carry the noise: file sample plus noiseAt(), saturated", counts);
        check(asFile == 30 && misplaced == 0, "the 30 other hops are the file's samples, before, between and after the faults", counts);
        check(numbersContinue && h.hops.back().overruns == 0, "hop numbers run on through both faults; nothing lost", hopRange(h));
    }
    finishEmg();
}

// ---- hand-sim telemetry -----------------------------------------------------------

// One telemetry line as hand-sim/telemetry.h describes it.
struct TeleLine {
    unsigned seq = 0, runId = 0, gen = 0, echo = 0, joints[5]{}, targets[5]{}, force = 0, limit = 0;
    unsigned long long tNs = 0, skipped = 0, refused = 0;
    char run[16]{}, driven[8]{}, object[16]{};
};

// The whole line must match: every key, in order, nothing after the closing brace.
bool parseTele(const std::string& text, TeleLine& l) {
    int end = -1;
    const int n = sscanf(text.c_str(),
                         "{\"v\":1,\"seq\":%u,\"tNs\":%llu,\"runId\":%u,\"run\":\"%15[A-Za-z]\",\"gen\":%u,\"echo\":%u,"
                         "\"joints\":[%u,%u,%u,%u,%u],\"targets\":[%u,%u,%u,%u,%u],\"force\":%u,\"limit\":%u,"
                         "\"driven\":%7[a-z],\"object\":%15[a-z0-9],\"skipped\":%llu,\"refused\":%llu}%n",
                         &l.seq, &l.tNs, &l.runId, l.run, &l.gen, &l.echo, &l.joints[0], &l.joints[1], &l.joints[2],
                         &l.joints[3], &l.joints[4], &l.targets[0], &l.targets[1], &l.targets[2], &l.targets[3],
                         &l.targets[4], &l.force, &l.limit, l.driven, l.object, &l.skipped, &l.refused, &end);
    return n == 22 && end == static_cast<int>(text.size());
}

struct Listener {
    int fd = -1;
    int port = 0;
};

// A socket bound to a free port on the loopback address. It refuses connections until
// listen() is called on it. rcvbuf > 0: asked for before listen, so accepted sockets have it.
Listener bindListener(int rcvbuf) {
    Listener l;
    l.fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    if (l.fd == -1 || (rcvbuf > 0 && setsockopt(l.fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf) == -1) ||
        bind(l.fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == -1 ||
        getsockname(l.fd, reinterpret_cast<sockaddr*>(&a), &len) == -1) {
        fprintf(stderr, "scenario: telemetry listener: %s\n", strerror(errno));
        exit(2);
    }
    l.port = ntohs(a.sin_port);
    return l;
}

// The next connection, or -1 when none came within `ms`.
int acceptWithin(const Listener& l, long ms) {
    pollfd p{l.fd, POLLIN, 0};
    if (poll(&p, 1, static_cast<int>(ms)) <= 0) return -1;
    return accept(l.fd, nullptr, nullptr);
}

struct Stream {
    std::vector<std::string> lines;  // complete lines, without the '\n'
    std::string partial;
    bool ended = false;  // the other side closed, or the connection failed
    std::vector<std::uint64_t> at;  // nowMs() when each line's last byte was read
};

// When the lines came, for a check's detail text: the first, and the longest silence.
std::string arrivals(const Stream& st, std::uint64_t from) {
    if (st.at.empty()) return "no line";
    std::uint64_t gap = st.at[0] - from, end = st.at[0];
    for (std::size_t i = 1; i < st.at.size(); ++i)
        if (st.at[i] - st.at[i - 1] > gap) gap = st.at[i] - st.at[i - 1], end = st.at[i];
    return "first after " + num(static_cast<long>(st.at[0] - from)) + " ms, longest silence " +
           num(static_cast<long>(gap)) + " ms ending at " + num(static_cast<long>(end - from)) + " ms";
}

// Read whatever arrives on `fd` for `ms`.
void receiveFor(int fd, long ms, Stream& st) {
    const std::uint64_t until = nowMs() + static_cast<std::uint64_t>(ms);
    while (!st.ended) {
        const std::uint64_t now = nowMs();
        if (now >= until) break;
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, static_cast<int>(until - now)) <= 0) continue;
        char buf[4096];
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) {
            st.ended = true;
            break;
        }
        for (ssize_t i = 0; i < n; ++i) {
            if (buf[i] == '\n') {
                st.lines.push_back(st.partial);
                st.partial.clear();
                st.at.push_back(nowMs());
            } else {
                st.partial.push_back(buf[i]);
            }
        }
    }
}

// Watch for `ms`: true if the run is Running with id `runId` at every poll.
bool staysRunning(long ms, std::uint32_t runId, msg::StatusReply* last = nullptr) {
    const std::uint64_t start = nowMs();
    while (nowMs() - start < static_cast<std::uint64_t>(ms)) {
        const msg::StatusReply s = status();
        if (last != nullptr) *last = s;
        if (s.run != msg::Run::Running || s.runId != runId) return false;
        sleepMs(2);
    }
    return true;
}

std::string runNow(const msg::StatusReply& s) {
    return std::string(kRunNames[static_cast<int>(s.run)]) + ", run " + num(s.runId) + ", " + kModeNames[s.mode];
}

// hand-sim with telemetry: no listener at first, then one that reads, one that writes back,
// one that closes, and one that comes back.
void simTelemetry() {
    const pid_t sup = startSupervisor("sim-telemetry");
    const Listener l = bindListener(0);
    const std::uint64_t t0 = nowMs();
    startHandSim({"-t", "127.0.0.1:" + num(l.port)});
    expectRun("run starts with nobody listening for telemetry", msg::Run::Running, 500);
    startProducer("2:0:20");  // grip until the scenario ends
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    msg::StatusReply s{};
    const std::uint64_t spent = nowMs() - t0;
    bool ok = staysRunning(spent < 500 ? static_cast<long>(500 - spent) : 1, 1, &s);
    check(ok, "still RUNNING 500 ms after the start, connections refused all that time",
          runNow(s) + " at " + num(static_cast<long>(nowMs() - t0)) + " ms");

    printf("scenario   -- the listener opens\n");
    listen(l.fd, 4);
    std::uint64_t t = nowMs();
    int fd = acceptWithin(l, 2000);
    check(fd != -1, "hand-sim connects within 2 s", fd != -1 ? num(static_cast<long>(nowMs() - t)) + " ms" : "no connection");
    Stream st;
    const std::uint64_t opened = nowMs();
    if (fd != -1) receiveFor(fd, 1000, st);
    long bad = 0, outOfOrder = 0, otherRun = 0, overLimit = 0, jointRange = 0;
    unsigned largestJoint = 0, largestLimit = 0;
    TeleLine prev, cur;
    bool havePrev = false;
    std::string firstBad;
    for (const std::string& text : st.lines) {
        if (!parseTele(text, cur)) {
            if (bad++ == 0) firstBad = text;
            continue;
        }
        if (havePrev && cur.seq <= prev.seq) ++outOfOrder;
        if (cur.runId != 1 || strcmp(cur.run, "Running") != 0) ++otherRun;
        if (cur.force > cur.limit || cur.limit > p::forceSensorMax) ++overLimit;
        for (unsigned j : cur.joints) {
            if (j > 900) ++jointRange;
            if (j > largestJoint) largestJoint = j;
        }
        if (cur.limit > largestLimit) largestLimit = cur.limit;
        prev = cur;
        havePrev = true;
    }
    check(st.lines.size() >= 25, "at least 25 lines in 1 s",
          num(static_cast<long>(st.lines.size())) + " lines, " + arrivals(st, opened));
    check(bad == 0 && havePrev, "every line has the documented keys in order", bad == 0 ? "0 bad" : num(bad) + " bad, first: " + firstBad);
    check(outOfOrder == 0, "seq strictly increasing", num(outOfOrder) + " out of order, last seq " + num(prev.seq));
    check(otherRun == 0, "every line says run 1, Running", num(otherRun) + " other");
    check(overLimit == 0, "force <= limit <= forceSensorMax in every line",
          num(overLimit) + " over, largest limit " + num(largestLimit) + ", last force " + num(prev.force));
    check(jointRange == 0 && largestJoint > 0, "joints within 0..900 and away from the rest pose",
          num(jointRange) + " out of range, largest joint " + num(largestJoint));
    const unsigned lastForce = prev.force;
    long took = waitFor(30, [lastForce](const msg::StatusReply& r) { return r.lastForce == lastForce; }, &s);
    check(took >= 0, "the last line's force is the supervisor's lastForce within two samples",
          "line " + num(lastForce) + ", status " + num(s.lastForce) + ", " + num(took) + " ms");
    printf("scenario   info  last line: %s\n", st.lines.empty() ? "(none)" : st.lines.back().c_str());

    printf("scenario   -- the listener writes 64 kB into the connection\n");
    long wrote = 0;
    if (fd != -1) {
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        char junk[1024];
        memset(junk, 'x', sizeof junk);
        const std::uint64_t until = nowMs() + 1000;
        while (wrote < 64 * 1024 && nowMs() < until) {
            const ssize_t n = send(fd, junk, sizeof junk, 0);
            if (n > 0) {
                wrote += n;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                pollfd w{fd, POLLOUT, 0};
                poll(&w, 1, 50);
            } else {
                break;
            }
        }
    }
    ok = staysRunning(500, 1, &s);
    check(ok, "still RUNNING 500 ms after bytes were written at hand-sim",
          runNow(s) + ", " + num(wrote) + " bytes taken by the connection");
    const unsigned seqBefore = prev.seq;
    Stream after;
    if (fd != -1) receiveFor(fd, 200, after);
    printf("scenario   info  lines on the same connection after the bytes: %ld%s\n", static_cast<long>(after.lines.size()),
           after.ended ? " (connection ended)" : "");

    printf("scenario   -- the listener closes the connection, then accepts again\n");
    if (fd != -1) close(fd);
    ok = staysRunning(500, 1, &s);
    check(ok, "still RUNNING 500 ms after the listener closed", runNow(s));
    t = nowMs();
    fd = acceptWithin(l, 3000);
    Stream again;
    if (fd != -1) receiveFor(fd, 500, again);
    TeleLine first;
    const bool resumed = !again.lines.empty() && parseTele(again.lines.front(), first) && first.seq > seqBefore;
    check(resumed, "hand-sim connects again and the lines resume with a higher seq",
          fd == -1 ? "no connection"
                   : num(static_cast<long>(again.lines.size())) + " lines, first seq " + num(first.seq) + " after " +
                         num(seqBefore) + ", connected after " + num(static_cast<long>(nowMs() - t) - 500) + " ms");
    s = status();
    check(s.run == msg::Run::Running && s.runId == 1, "run 1 is RUNNING at the end", runNow(s));
    if (fd != -1) close(fd);
    close(l.fd);
    finish(sup);
}

long sentSamples(const std::string& path) {
    long n = 0;
    for (const std::string& line : readLines(path))
        if (line.rfind("S ", 0) == 0) ++n;
    return n;
}

// A listener that accepts and never reads: the force loop keeps its cadence.
void simTelemetryStalled() {
    const pid_t sup = startSupervisor("sim-telemetry-stalled");
    const Listener l = bindListener(1024);
    listen(l.fd, 8);
    startHandSim({"-t", "127.0.0.1:" + num(l.port)});
    const std::string record = gOut + "/" + gScenario + ".force.1.sent";
    expectRun("run starts", msg::Run::Running, 500);
    startProducer("2:0:20");
    expectMode("ACTIVE after the power-on streak", kActive, 1000);
    const int fd = acceptWithin(l, 2000);
    check(fd != -1, "hand-sim connects to the listener", fd != -1 ? "connected" : "no connection");

    const long kStallMs = 3000, kPeriodMs = 10;  // hand-sim's default send period
    const long before = sentSamples(record);
    const std::uint64_t t = nowMs();
    msg::StatusReply s{};
    const bool ok = staysRunning(kStallMs, 1, &s);
    const long watched = static_cast<long>(nowMs() - t);
    const long sent = sentSamples(record) - before;
    check(ok, "RUNNING at every poll while the listener reads nothing for 3 s", runNow(s) + " after " + num(watched) + " ms");
    const long full = kStallMs / kPeriodMs;
    check(sent * 10 >= full * 8, "hand-sim sent at least 80 % of its force samples in that time",
          num(sent) + " of " + num(full) + " in " + num(watched) + " ms (guest time)");
    int unread = 0;
    if (fd != -1) ioctl(fd, FIONREAD, &unread);
    int waiting = 0;  // connections hand-sim made after its send timed out, never accepted
    for (int c; (c = acceptWithin(l, 0)) != -1; close(c)) ++waiting;
    printf("scenario   info  unread bytes on the stalled connection: %d; later connections waiting: %d\n", unread, waiting);
    if (fd != -1) close(fd);
    close(l.fd);
    finish(sup);
}

// ---- scheduling as the kernel reports it -------------------------------------------------

// One thread of another process, from that process's /proc entry: nothing here comes from what
// the process says about itself.
struct ThreadSeen {
    int tid = 0;
    int policy = 0;
    int priority = 0;       // at this moment; see checkSched() for a thread that serves messages
    int lastCpu = 0;
    bool haveMask = false;
    unsigned runMask = 0;
    unsigned inheritMask = 0;
};

// Every thread of `pid`. The run mask is asked for with the thread-control command that returns
// the masks and changes nothing when the masks it is handed are zero. Empty, with `why`: the
// process could not be read.
std::vector<ThreadSeen> kernelThreads(pid_t pid, std::string& why) {
    std::vector<ThreadSeen> out;
    char path[40];
    snprintf(path, sizeof path, "/proc/%d/as", static_cast<int>(pid));
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        why = std::string(path) + ": " + strerror(errno);
        return out;
    }
    for (pthread_t next = 1;;) {
        procfs_status st{};
        st.tid = next;
        if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, nullptr) != EOK) break;   // no thread with this or a higher number
        ThreadSeen t;
        t.tid = static_cast<int>(st.tid);
        t.policy = st.policy;
        t.priority = st.priority;
        t.lastCpu = st.last_cpu;
        procfs_threadctl tc{};
        tc.tid = static_cast<std::uint32_t>(st.tid);
        tc.cmd = _NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT;
        unsigned masks[3] = {1, 0, 0};   // size in words (at most 32 CPUs here), run mask, inherit mask
        memcpy(tc.data, masks, sizeof masks);
        const int rc = devctl(fd, DCMD_PROC_THREADCTL, &tc, sizeof tc, nullptr);
        if (rc == EOK) {
            memcpy(masks, tc.data, sizeof masks);
            t.haveMask = true;
            t.runMask = masks[1];
            t.inheritMask = masks[2];
        } else if (why.empty()) {
            why = std::string("run mask of ") + path + " tid " + num(t.tid) + ": " + strerror(rc);
        }
        out.push_back(t);
        next = st.tid + 1;
    }
    close(fd);
    if (out.empty() && why.empty()) why = std::string(path) + ": no thread listed";
    return out;
}

const char* policyName(int policy) {
    switch (policy) {
        case SCHED_FIFO: return "FIFO";
        case SCHED_RR: return "RR";
        case SCHED_OTHER: return "OTHER";
        case SCHED_SPORADIC: return "SPORADIC";
    }
    return "?";
}

std::string maskText(unsigned mask) {
    char hex[16];
    snprintf(hex, sizeof hex, "0x%x", mask);
    std::string cpus;
    for (int cpu = 0; cpu < 32; ++cpu)
        if ((mask >> cpu) & 1u) cpus += (cpus.empty() ? "CPU " : ", ") + num(cpu);
    return std::string(hex) + " (" + (cpus.empty() ? "no CPU" : cpus) + ")";
}

// Reads every thread of `pid` `samples` times, 20 ms apart, prints one line per thread and
// checks: at least one thread (exactly `threads` if that is not 0), the same threads in every
// read; every thread SCHED_FIFO with a run mask and inherit mask of exactly the row's CPU (all
// `cpus` CPUs for a row that is not pinned) in every read; and its priority the row's in every
// read. `second`, if given, is the row of thread 2 instead. `clients`: priorities of the
// processes whose messages this process serves. The kernel runs a thread that has received a
// message at the sender's priority until the thread receives the next one (the channel is not
// a fixed-priority one), and reports that number as the thread's priority; so for such a
// process a read may show a client's priority, and the row's must be there in at least one read.
bool checkSched(const std::string& who, pid_t pid, const sched::Entry& row, int threads, int cpus, const char* what,
                const sched::Entry* second = nullptr, const std::vector<int>& clients = {}, int samples = 10) {
    struct Sum {
        ThreadSeen first;
        std::vector<std::pair<int, int>> ranAt;   // priority, reads
        std::vector<int> ranOn;
        bool same = true;
    };
    std::vector<Sum> sums;
    std::string why;
    bool sameThreads = true;
    for (int i = 0; i < samples; ++i) {
        if (i != 0) sleepMs(20);
        const std::vector<ThreadSeen> seen = kernelThreads(pid, why);
        if (i == 0) {
            for (const ThreadSeen& t : seen) sums.push_back({t, {}, {}, true});
        } else if (seen.size() != sums.size()) {
            sameThreads = false;
            continue;
        }
        for (std::size_t k = 0; k < seen.size() && k < sums.size(); ++k) {
            const ThreadSeen& t = seen[k];
            Sum& u = sums[k];
            u.same = u.same && t.tid == u.first.tid && t.policy == u.first.policy && t.haveMask == u.first.haveMask &&
                     t.runMask == u.first.runMask && t.inheritMask == u.first.inheritMask;
            bool known = false;
            for (auto& v : u.ranAt) {
                if (v.first != t.priority) continue;
                ++v.second;
                known = true;
            }
            if (!known) u.ranAt.push_back({t.priority, 1});
            known = false;
            for (int v : u.ranOn) known = known || v == t.lastCpu;
            if (!known) u.ranOn.push_back(t.lastCpu);
        }
    }
    const unsigned all = cpus >= 32 ? ~0u : (1u << cpus) - 1u;
    bool ok = !sums.empty() && sameThreads && (threads == 0 || static_cast<int>(sums.size()) == threads);
    std::string observed;
    for (const Sum& u : sums) {
        const ThreadSeen& t = u.first;
        const sched::Entry& want = second != nullptr && t.tid == 2 ? *second : row;
        const unsigned wantMask = want.cpu == sched::kNotPinned ? all : 1u << want.cpu;
        bool own = false, others = true;
        std::string ranAt, ranOn;
        for (const auto& v : u.ranAt) {
            bool client = false;
            for (int c : clients) client = client || c == v.first;
            if (v.first == want.priority) own = true;
            else others = others && client;
            ranAt += (ranAt.empty() ? "" : ", ") + num(v.first) + " in " + num(v.second);
        }
        for (int v : u.ranOn) ranOn += (ranOn.empty() ? "" : ", ") + num(v);
        const bool good = u.same && t.policy == SCHED_FIFO && own && others && t.haveMask && t.runMask == wantMask && t.inheritMask == wantMask;
        ok = ok && good;
        printf("scenario   info  kernel: %-12s pid %d tid %d: policy %s, run mask %s, inherit mask %s; priority %s of %d reads;"
               " last ran on CPU %s%s%s\n",
               who.c_str(), static_cast<int>(pid), t.tid, policyName(t.policy), t.haveMask ? maskText(t.runMask).c_str() : "NOT READ",
               t.haveMask ? maskText(t.inheritMask).c_str() : "NOT READ", ranAt.c_str(), samples, ranOn.c_str(),
               u.same ? "" : "; policy or masks NOT the same in every read", good ? "" : "  <-- not the table's row");
        observed += (observed.empty() ? "" : "; ") + std::string("tid ") + num(t.tid) + " " + policyName(t.policy) + " priority " + ranAt +
                    " read(s), mask " + (t.haveMask ? maskText(t.runMask) : std::string("not read"));
    }
    if (sums.empty()) observed = why;
    else if (!sameThreads) observed += "; the number of threads changed between reads";
    check(ok, what, observed);
    return ok;
}

// The scheduling table on the real pipeline, as the kernel reports it. The launcher starts the
// pipeline with telemetry (so hand-sim's telemetry thread exists) and status lines (so its own
// writer thread exists); every thread of the five processes is read from /proc and compared
// with common/sched.h; classifier 1 is killed on request and classifier 2 must have the same
// row; the supervisor's receive loop is at 40 in every status the launcher got.
void launchSched() {
    const std::string name = "launch-sched";
    const int cpus = static_cast<int>(_syspage_ptr->num_cpu);
    const Listener tele = bindListener(262144);
    listen(tele.fd, 4);
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s", "-t", "127.0.0.1:" + num(tele.port)});
    const std::string& log = l.logFile;
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0 && line.find("run=Running runId=1") != std::string::npos,
          "the pipeline the launcher started reaches ACTIVE in run 1: commands and force samples are being taken",
          active1 > 0 ? lineText(line) : "no such line");
    const int teleFd = acceptWithin(tele, 2000);
    check(teleFd != -1, "hand-sim's telemetry thread is connected to this scenario's listener", teleFd != -1 ? "connected" : "no connection");

    std::string ownLine, supLine, simLine, emgLine, clfLine;
    waitForLine(log, "scheduling: launcher pid ", 0, &ownLine);
    waitForLine(log, "scheduling: supervisor pid ", 0, &supLine);
    waitForLine(log, "scheduling: hand-sim pid ", 0, &simLine);
    waitForLine(log, "scheduling: emg-resmgr pid ", 0, &emgLine);
    waitForLine(log, "scheduling: classifier 1 pid ", 0, &clfLine);
    const long sup = numberAfter(supLine, "scheduling: supervisor pid ");
    const long sim = numberAfter(simLine, "scheduling: hand-sim pid ");
    const long emg = numberAfter(emgLine, "scheduling: emg-resmgr pid ");
    const long clf1 = numberAfter(clfLine, "scheduling: classifier 1 pid ");
    const bool said = ownLine.find("runs with FIFO priority 8, not pinned") != std::string::npos &&
                      supLine.find("started with FIFO priority 40, CPU 0") != std::string::npos &&
                      simLine.find("started with FIFO priority 20, CPU 0") != std::string::npos &&
                      emgLine.find("started with FIFO priority 30, CPU 1") != std::string::npos &&
                      clfLine.find("started with FIFO priority 10, CPU 1") != std::string::npos;
    check(said, "the launcher's start lines name the priority and CPU it asked for: itself 8 not pinned, 40/0, 20/0, 30/1, 10/1",
          lineText(ownLine) + " | " + lineText(supLine) + " | " + lineText(simLine) + " | " + lineText(emgLine) + " | " + lineText(clfLine));
    if (active1 < 0 || sup <= 0 || sim <= 0 || emg <= 0 || clf1 <= 0) {
        check(false, "the pids of the four children are in the launcher's log", "missing");
        if (teleFd != -1) close(teleFd);
        close(tele.fd);
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    check(cpus == 2, "the guest has the 2 CPUs the table is written for", num(cpus) + " CPU(s)");

    printf("scenario   -- every thread as the kernel reports it (/proc/<pid>/as), reads 20 ms apart; QEMU guest\n");
    checkSched("launcher", l.pid, sched::kLauncher, 2, cpus, "kernel: launcher, both threads: FIFO 8, every CPU");
    checkSched("supervisor", static_cast<pid_t>(sup), sched::kSupervisor, 0, cpus, "kernel: supervisor, every thread: FIFO 40, CPU 0");
    checkSched("emg-resmgr", static_cast<pid_t>(emg), sched::kEmgResmgr, 0, cpus,
               "kernel: emg-resmgr, every thread: FIFO, CPU 1, priority 30 or, serving the classifier's read, the classifier's 10", nullptr,
               {sched::kClassifier.priority}, 40);
    checkSched("hand-sim", static_cast<pid_t>(sim), sched::kHandSim, 2, cpus,
               "kernel: hand-sim: thread 1 (physics, force exchange) FIFO 20, thread 2 (telemetry) FIFO 5, both CPU 0", &sched::kTelemetry);
    checkSched("classifier 1", static_cast<pid_t>(clf1), sched::kClassifier, 0, cpus, "kernel: classifier 1, every thread: FIFO 10, CPU 1");

    printf("scenario   -- kill request for classifier 1 of run 1\n");
    expectFaultctl({"kill-classifier", "1", "1"}, "accepted", 0, "the launcher accepts the kill of classifier 1 in run 1");
    std::string spawn2Line, sched2Line, auth2Line, active2Line;
    const long spawn2 = waitForLine(log, "spawn classifier 2 pid ", 3000, &spawn2Line, active1);
    const long clf2 = numberAfter(spawn2Line, "spawn classifier 2 pid ");
    const long auth2 = waitForLine(log, "authorize producer: classifier 2 pid " + num(clf2) + ": ok", 1000, &auth2Line, spawn2);
    waitForLine(log, "scheduling: classifier 2 pid " + num(clf2) + " started with FIFO priority 10, CPU 1", 0, &sched2Line, spawn2);
    const long active2 = waitForLine(log, "mode=ACTIVE", 4000, &active2Line, auth2);
    check(spawn2 > 0 && auth2 > 0 && clf2 > 0 && clf2 != clf1 && !sched2Line.empty() && active2 > 0 &&
              active2Line.find("run=Running runId=1") != std::string::npos,
          "classifier 2 is started with the same row and authorized, and run 1 is ACTIVE again with it",
          (sched2Line.empty() ? "spawn: " + lineText(spawn2Line) : lineText(sched2Line)) + "; " +
              (active2 > 0 ? lineText(active2Line) : std::string("not ACTIVE again")));
    if (clf2 > 0) {
        checkSched("classifier 2", static_cast<pid_t>(clf2), sched::kClassifier, 0, cpus,
                   "kernel: the respawned classifier, every thread: FIFO 10, CPU 1");
    }
    printf("scenario   -- the others once more, after the respawn\n");
    checkSched("launcher", l.pid, sched::kLauncher, 2, cpus,
               "kernel, second read: launcher back at 8 after it served faultctl's request (a client at 10)");
    checkSched("supervisor", static_cast<pid_t>(sup), sched::kSupervisor, 0, cpus, "kernel, second read: supervisor unchanged");
    checkSched("emg-resmgr", static_cast<pid_t>(emg), sched::kEmgResmgr, 0, cpus, "kernel, second read: emg-resmgr unchanged", nullptr,
               {sched::kClassifier.priority}, 40);
    checkSched("hand-sim", static_cast<pid_t>(sim), sched::kHandSim, 2, cpus, "kernel, second read: hand-sim unchanged", &sched::kTelemetry);

    // The launcher writes a line for the first status and for every status whose receive
    // priority differs from the one before. It asks every 10 ms, so one line that says 40 means
    // 40 in every status of the run, the ones after commands and force samples included.
    Stream st;
    if (teleFd != -1) receiveFor(teleFd, 200, st);
    long prioLines = 0, prioOther = 0;
    std::string prioText;
    for (const std::string& text : readLines(log)) {
        const long v = numberAfter(text, "supervisor's receive loop ran at priority ");
        if (v < 0) continue;
        ++prioLines;
        if (v != 40) ++prioOther;
        prioText += (prioText.empty() ? "" : " | ") + lineText(text);
    }
    check(prioLines == 1 && prioOther == 0 && active2 > 0,
          "the supervisor's receive loop ran at 40 in every status of the run, after classifier commands and force samples",
          prioLines == 0 ? std::string("no such line") : prioText);
    check(!st.lines.empty(), "telemetry lines arrive from the thread at priority 5", num(static_cast<long>(st.lines.size())) + " line(s) waiting or read in 200 ms");
    const bool noFail = waitForLine(log, "run=Failed", 0) == -1 && waitForLine(log, "runId=2", 0) == -1;
    check(noFail, "run 1 never failed and no second run was started", noFail ? "run 1 only" : "a failed run or run 2 is in the log");

    if (teleFd != -1) close(teleFd);
    close(tele.fd);
    const int rc = finishLauncher(l, SIGTERM, 3000);
    check(rc == 0, "SIGTERM: the launcher stops the pipeline and exits 0", "exit " + num(rc));
}

// ---- policy types as the kernel reports them ---------------------------------------------

// The type and the user ids of another process, from that process's /proc entry (as
// `pidin -f an_` reads the type): nothing here comes from what the process says about itself.
// The type's name is the policy file's for that id (/proc/boot/secpol.bin, where
// qnx/secpol-push.sh links the pushed policy).
struct TypeSeen {
    bool ok = false;
    std::string why;
    std::uint32_t typeId = 0;
    std::string typeName;   // "(no name)" when the policy file has none for the id
    long uid = -1, euid = -1, gid = -1, egid = -1;
};

TypeSeen kernelType(pid_t pid) {
    TypeSeen t;
    char path[40];
    snprintf(path, sizeof path, "/proc/%d/as", static_cast<int>(pid));
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        t.why = std::string(path) + ": " + strerror(errno);
        return t;
    }
    procfs_info info{};
    const int rc = devctl(fd, DCMD_PROC_INFO, &info, sizeof info, nullptr);
    close(fd);
    if (rc != EOK) {
        t.why = std::string(path) + ": " + strerror(rc);
        return t;
    }
    t.ok = true;
    t.typeId = info.type_id;
    t.uid = static_cast<long>(info.uid);
    t.euid = static_cast<long>(info.euid);
    t.gid = static_cast<long>(info.gid);
    t.egid = static_cast<long>(info.egid);
    static secpol_file_t* policy = secpol_open(nullptr, 0);   // the default file, opened once
    const char* name = policy != nullptr ? secpol_get_type_name(policy, info.type_id) : nullptr;
    t.typeName = name != nullptr ? name : policy != nullptr ? "(no name)" : "(policy file not opened)";
    return t;
}

std::string kernelTypeText(pid_t pid) {
    const TypeSeen t = kernelType(pid);
    if (!t.ok) return t.why;
    return "pid " + num(static_cast<long>(pid)) + ": kernel type id " + num(static_cast<long>(t.typeId)) + " = " + t.typeName + ", uid " +
           num(t.uid) + ", euid " + num(t.euid);
}

// The type's name on one of the launcher's lines: the word after `key`, up to a ':' or a space.
std::string wordAfter(const std::string& line, const std::string& key) {
    const std::size_t at = line.find(key);
    if (at == std::string::npos) return "";
    std::size_t end = at + key.size();
    while (end < line.size() && line[end] != ':' && line[end] != ' ') ++end;
    return line.substr(at + key.size(), end - at - key.size());
}

// The user id and group id the launcher starts the classifier under (launcher/lifecycle.h,
// kClassifierUid and kClassifierGid), written here a second time on purpose.
const long kClassifierId = 2001;

// One process: the kernel's type for `pid` is `want` and the launcher's line names the same;
// its real and effective user id and group id are `wantId` (0: root, and the launcher's line
// names no user id; otherwise the line's `uid` names the same number).
bool checkType(const std::string& who, long pid, const std::string& line, const std::string& key, const char* want, long wantId = 0) {
    const std::string said = wordAfter(line, key);
    const std::string saidUid = wordAfter(line, " uid ");
    const TypeSeen t = pid > 0 ? kernelType(static_cast<pid_t>(pid)) : TypeSeen{};
    const std::string seen = !t.ok ? (pid > 0 ? t.why : std::string("no pid in the launcher's log"))
                                   : kernelTypeText(static_cast<pid_t>(pid)) + ", gid " + num(t.gid) + ", egid " + num(t.egid) +
                                         "; the launcher's line says " + (said.empty() ? std::string("nothing") : said) +
                                         (saidUid.empty() ? std::string(", no user id") : ", uid " + saidUid);
    const bool ids = t.uid == wantId && t.euid == wantId && t.gid == wantId && t.egid == wantId &&
                     (wantId == 0 ? saidUid.empty() : saidUid == num(wantId));
    const bool ok = t.ok && t.typeId != 0 && t.typeName == want && said == want && ids;
    printf("scenario   info  type: %-12s %s\n", who.c_str(), seen.c_str());
    check(ok,
          ("kernel: " + who + " runs as type " + want + ", as its spawn line says, " +
           (wantId == 0 ? std::string("and as root") : "under user id and group id " + num(wantId) + ", as the line says"))
              .c_str(),
          seen);
    return ok;
}

// The policy's types on the real pipeline, as the kernel reports them: the launcher, its four
// children, the classifier started after a kill, and the CPU load.
void launchTypes() {
    const std::string name = "launch-types";
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"});
    const std::string& log = l.logFile;
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0 && line.find("run=Running runId=1") != std::string::npos,
          "the pipeline the launcher started under the policy reaches ACTIVE in run 1", active1 > 0 ? lineText(line) : "no such line");
    if (active1 < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    std::uint32_t policy = 0;
    const bool havePolicy = secpol_get_policy_id(&policy) == 0 && policy != SECPOL_POLICY_ID_NO_POLICY;
    check(havePolicy, "a security policy is in force in the guest", havePolicy ? "policy id " + num(static_cast<long>(policy)) : "none");
    const TypeSeen self = kernelType(getpid());
    check(self.ok && self.typeId == 0, "this scenario runner itself is untyped (type id 0, `default`)",
          self.ok ? "type id " + num(static_cast<long>(self.typeId)) + " = " + self.typeName : self.why);

    std::string ownLine, supLine, simLine, emgLine, clfLine;
    waitForLine(log, "policy: launcher pid ", 0, &ownLine);
    waitForLine(log, "spawn supervisor pid ", 0, &supLine);
    waitForLine(log, "spawn hand-sim pid ", 0, &simLine);
    waitForLine(log, "spawn emg-resmgr pid ", 0, &emgLine);
    waitForLine(log, "spawn classifier 1 pid ", 0, &clfLine);
    const long own = numberAfter(ownLine, "policy: launcher pid ");
    check(own == static_cast<long>(l.pid), "the launcher's policy line names its own pid", lineText(ownLine));
    printf("scenario   -- type and user id of each process as the kernel reports them (/proc/<pid>/as)\n");
    checkType("launcher", l.pid, ownLine, " runs as type ", "sh_launcher_t");
    checkType("supervisor", numberAfter(supLine, "spawn supervisor pid "), supLine, " type ", "sh_supervisor_t");
    checkType("hand-sim", numberAfter(simLine, "spawn hand-sim pid "), simLine, " type ", "sh_handsim_t");
    checkType("emg-resmgr", numberAfter(emgLine, "spawn emg-resmgr pid "), emgLine, " type ", "sh_resmgr_t");
    const long clf1 = numberAfter(clfLine, "spawn classifier 1 pid ");
    checkType("classifier 1", clf1, clfLine, " type ", "sh_classifier_t", kClassifierId);

    printf("scenario   -- the CPU load, on request\n");
    const long before = static_cast<long>(readLines(log).size());
    expectFaultctl({"flood", "1"}, "accepted", 0, "the launcher accepts the flood in run 1");
    std::string loadLine, endedLine;
    const long spawned = waitForLine(log, "spawn load pid ", 1000, &loadLine, before);
    checkType("load", numberAfter(loadLine, "spawn load pid "), loadLine, " type ", "sh_load_t");
    const long ended = waitForLine(log, "load ended: ", 4000, &endedLine, spawned > 0 ? spawned : before);
    check(ended > 0 && endedLine.find("load ended: exit 0 after ") != std::string::npos,
          "the typed load ran its time and ended by itself with exit 0", ended > 0 ? lineText(endedLine) : "no `load ended` line in 4 s");
    std::string backLine;
    const long back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &backLine, ended > 0 ? ended : before);
    check(back > 0, "after the load run 1 is ACTIVE again", back > 0 ? lineText(backLine) : "not ACTIVE again in 4 s");

    printf("scenario   -- kill request for classifier 1 of run 1\n");
    const long beforeKill = static_cast<long>(readLines(log).size());
    expectFaultctl({"kill-classifier", "1", "1"}, "accepted", 0, "the launcher accepts the kill of classifier 1 in run 1");
    std::string spawn2Line, auth2Line, active2Line;
    const long spawn2 = waitForLine(log, "spawn classifier 2 pid ", 3000, &spawn2Line, beforeKill);
    const long clf2 = numberAfter(spawn2Line, "spawn classifier 2 pid ");
    const long auth2 = waitForLine(log, "authorize producer: classifier 2 pid " + num(clf2) + ": ok", 1000, &auth2Line, spawn2);
    const long active2 = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &active2Line, auth2);
    check(spawn2 > 0 && clf2 > 0 && clf2 != clf1 && auth2 > 0 && active2 > 0,
          "classifier 2 is started and authorized, and run 1 is ACTIVE again with it",
          active2 > 0 ? lineText(spawn2Line) + "; " + lineText(active2Line) : "not ACTIVE again with classifier 2");
    checkType("classifier 2", clf2, spawn2Line, " type ", "sh_classifier_t", kClassifierId);

    const bool noFail = waitForLine(log, "run=Failed", 0) == -1 && waitForLine(log, "runId=2", 0) == -1;
    check(noFail, "run 1 never failed and no second run was started", noFail ? "run 1 only" : "a failed run or run 2 is in the log");
    const int rc = finishLauncher(l, SIGTERM, 3000);
    check(rc == 0, "SIGTERM: the launcher stops the pipeline and exits 0", "exit " + num(rc));
}

// ---- classifier starvation: the CPU load ------------------------------------------------

// A program started by the scenario itself with SCHED_FIFO, a priority and one CPU, as spawn
// attributes (as the launcher starts its children). `capture`: its stdout comes back on outFd.
struct Started {
    pid_t pid = -1;
    int outFd = -1;
};

Started spawnAt(const std::vector<std::string>& args, const sched::Entry& row, bool capture, const char* extraEnv = nullptr) {
    Started s;
    int fds[2] = {-1, -1};
    if (capture && pipe(fds) != 0) {
        fprintf(stderr, "scenario: pipe: %s\n", strerror(errno));
        exit(2);
    }
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    std::vector<char*> env;
    for (char** e = environ; *e != nullptr; ++e) env.push_back(*e);
    if (extraEnv != nullptr) env.push_back(const_cast<char*>(extraEnv));
    env.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (capture) {
        posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&fa, fds[0]);
        posix_spawn_file_actions_addclose(&fa, fds[1]);
    }
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sched_param sp{};
    sp.sched_priority = row.priority;
    int rc = posix_spawnattr_setschedpolicy(&attr, SCHED_FIFO);
    if (rc == 0) rc = posix_spawnattr_setschedparam(&attr, &sp);
    if (rc == 0) rc = pthread_spawnattr_setrunmask_np(&attr, std::uint64_t{1} << row.cpu);
    if (rc == 0) rc = posix_spawnattr_setxflags(&attr, POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM | POSIX_SPAWN_EXPLICIT_CPU);
    const std::string path = args[0][0] == '/' ? args[0] : gBin + "/" + args[0];   // a full path: a program of the guest
    fflush(stdout);
    if (rc == 0) rc = posix_spawn(&s.pid, path.c_str(), &fa, &attr, argv.data(), env.data());
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (capture) close(fds[1]);
    if (rc != 0) {
        fprintf(stderr, "scenario: cannot start %s at FIFO %d on CPU %d: %s\n", path.c_str(), row.priority, row.cpu, strerror(rc));
        exit(2);
    }
    gChildren.push_back(s.pid);
    s.outFd = capture ? fds[0] : -1;
    return s;
}

// Everything a captured program wrote; call after it has ended.
std::string readAll(int fd) {
    std::string text;
    char buf[512];
    for (ssize_t n; (n = read(fd, buf, sizeof buf)) > 0;) text.append(buf, static_cast<std::size_t>(n));
    close(fd);
    return text;
}

std::string capturedSoFar() {
    pthread_mutex_lock(&gCapturedLock);
    const std::string copy = gCaptured;
    pthread_mutex_unlock(&gCapturedLock);
    return copy;
}

// The two lines cpu-load prints (load/main.cpp), for one pid, out of any text.
struct LoadSaid {
    bool started = false, ended = false, testMode = false;
    long priority = -1, elapsedMs = -1;
    unsigned long runMask = 0;
    unsigned long long startNs = 0, endNs = 0, passes = 0;
    std::string policy, startLine, endLine;
};

LoadSaid loadSaid(const std::string& text, long pid) {
    LoadSaid s;
    const std::string startKey = "cpu-load   start pid " + num(pid) + " ";
    const std::string endKey = "cpu-load   end pid " + num(pid) + " ";
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        char policy[16] = "";
        if (line.compare(0, startKey.size(), startKey) == 0 &&
            sscanf(line.c_str() + startKey.size(), "policy %15s priority %ld runmask 0x%lx startNs %llu", policy, &s.priority, &s.runMask,
                   &s.startNs) == 4) {
            s.started = true;
            s.policy = policy;
            s.startLine = line;
            s.testMode = line.find("TEST: no clock bound") != std::string::npos;
        } else if (line.compare(0, endKey.size(), endKey) == 0 &&
                   sscanf(line.c_str() + endKey.size(), "elapsedMs %ld passes %llu endNs %llu", &s.elapsedMs, &s.passes, &s.endNs) == 3) {
            s.ended = true;
            s.endLine = line;
        }
    }
    return s;
}

// The load by itself: no launcher, no pipeline, nobody sends it anything. At the load's row it
// ends by its own clock after 2000 ms; with its clock check switched off by the test-only
// environment variable, its own timer ends it at 2500 ms. Times are QEMU guest times.
void loadAlone() {
    gScenario = "load-alone";
    const int cpus = static_cast<int>(_syspage_ptr->num_cpu);
    const long kLoad = static_cast<long>(control::kLoadMs), kBound = static_cast<long>(control::kLoadBoundMs), kWithin = 100;
    check(cpus == 2, "the guest has the 2 CPUs the table is written for", num(cpus) + " CPU(s)");

    printf("scenario   -- cpu-load at the load's row (FIFO %d, CPU %d); nothing is sent to it\n", sched::kLoad.priority, sched::kLoad.cpu);
    std::uint64_t from = nowMs();
    Started a = spawnAt({"cpu-load"}, sched::kLoad, true);
    sleepMs(100);
    checkSched("load", a.pid, sched::kLoad, 1, cpus, "kernel: the load, one thread: FIFO 15, CPU 1");
    int rc = waitExit(a.pid, 4000);
    long took = static_cast<long>(nowMs() - from);
    LoadSaid said = loadSaid(readAll(a.outFd), a.pid);
    printf("scenario   info  %s\nscenario   info  %s\n", said.startLine.c_str(), said.endLine.c_str());
    check(said.started && said.policy == "FIFO" && said.priority == sched::kLoad.priority && said.runMask == (1ul << sched::kLoad.cpu),
          "the load's own start line gives the same row", said.startLine);
    check(rc == 0 && said.ended && said.elapsedMs >= kLoad && said.elapsedMs <= kLoad + kWithin && took >= kLoad && took <= kLoad + kWithin + 100,
          "first bound: it exits 0 by itself, 2000 ms to 2100 ms after its start by its own clock (the scenario's own count: at most 2200 ms)",
          "exit " + num(rc) + ", its end line: " + num(said.elapsedMs) + " ms; collected " + num(took) + " ms after the spawn");
    printf("scenario   info  load-alone: load length %ld ms by its own clock, %llu passes (QEMU guest times)\n", said.elapsedMs, said.passes);

    printf("scenario   -- once more with the clock check switched off (test-only environment variable): only its timer can end it\n");
    from = nowMs();
    Started b = spawnAt({"cpu-load"}, sched::kLoad, true, "STEADYHAND_LOAD_TEST_NO_CLOCK_BOUND=1");
    rc = waitExit(b.pid, 4000);
    took = static_cast<long>(nowMs() - from);
    said = loadSaid(readAll(b.outFd), b.pid);
    printf("scenario   info  %s\n", said.startLine.c_str());
    check(said.started && said.testMode && !said.ended && said.priority == sched::kLoad.priority,
          "the second load says it runs without its clock bound, and prints no end line", said.startLine);
    check(rc == 128 + SIGALRM && took >= kBound && took <= kBound + kWithin + 100,
          "second bound: its own timer's signal ends it 2500 ms after its start (the scenario's own count: 2500 ms to 2700 ms)",
          (rc == -1 ? std::string("NOT ended in 4 s, killed by the scenario") : "ended with status " + num(rc) + " (128 + signal " + num(rc - 128) + ")") +
              ", collected " + num(took) + " ms after the spawn");
    printf("scenario   info  load-alone: ended by its timer after %ld ms (the scenario's count; QEMU guest times)\n", took);
}

// The supervisor's records of an audit run, written at its exit: every input with the mode
// after it (.trace), its stamp (.times: microseconds since the supervisor's start, .meas: that
// start on CLOCK_MONOTONIC) and, for a force input, its age (.meas).
struct LogLine {
    int kind = -1;   // 0 tick, 1 command, 2 rejected command, 3 force, 4 session replacement; -1: R
    int mode = -1;
    unsigned long long ns = 0;   // CLOCK_MONOTONIC
    long ageUs = -1;             // force inputs only
};

struct RunLog {
    bool ok = false;
    std::string why;
    long runs = 0;
    std::vector<LogLine> lines;
};

RunLog readRunLog(const std::string& prefix) {
    RunLog log;
    const std::vector<std::string> trace = readLines(prefix + ".trace"), times = readLines(prefix + ".times"), meas = readLines(prefix + ".meas");
    unsigned long long startNs = 0;
    if (meas.empty() || sscanf(meas[0].c_str(), "start %llu", &startNs) != 1) {
        log.why = "no start line in " + prefix + ".meas";
        return log;
    }
    if (trace.empty() || trace.size() != times.size()) {
        log.why = ".trace has " + num(static_cast<long>(trace.size())) + " lines, .times " + num(static_cast<long>(times.size()));
        return log;
    }
    if (trace.back() == "INCOMPLETE") {
        log.why = "the step log is INCOMPLETE";
        return log;
    }
    std::size_t nextMeas = 1;
    for (std::size_t i = 0; i < trace.size(); ++i) {
        LogLine l;
        if (trace[i] == "R") {
            ++log.runs;
            log.lines.push_back(l);
            continue;
        }
        long a = 0, b = 0, c = 0, seq = 0;
        unsigned long long us = 0;
        if (sscanf(trace[i].c_str(), "%d %ld %ld %ld %d", &l.kind, &a, &b, &c, &l.mode) != 5 || sscanf(times[i].c_str(), "%llu %ld", &us, &seq) != 2) {
            log.why = "line " + num(static_cast<long>(i) + 1) + " of the step log is not readable";
            return log;
        }
        l.ns = startNs + us * 1000ull;
        if (l.kind == 3) {
            long measSeq = 0, age = 0;
            if (nextMeas >= meas.size() || sscanf(meas[nextMeas].c_str(), "%ld %ld", &measSeq, &age) != 2 || measSeq != seq) {
                log.why = "force input at line " + num(static_cast<long>(i) + 1) + " has no line of its sample number in .meas";
                return log;
            }
            ++nextMeas;
            l.ageUs = age;
        }
        log.lines.push_back(l);
    }
    log.ok = true;
    return log;
}

// What the step log holds for the time from `from` to `to` (CLOCK_MONOTONIC, ns).
struct Span {
    long ticks = 0, commands = 0, forces = 0, notActive = 0;
    long maxAgeUs = -1, maxAgeOutsideUs = -1;
    long fallbackUs = -1;            // from `from` to the first input after which the mode is not ACTIVE
    long commandsBeforeFallback = 0, commandsAfterFallback = 0;   // inside the span
    long activeAgainUs = -1;         // from `to` to the first input after it with mode ACTIVE
    long recoveringSeen = 0;         // inputs after `to` and before that one with mode RECOVERING
};

Span spanOf(const RunLog& log, unsigned long long from, unsigned long long to) {
    Span s;
    for (const LogLine& l : log.lines) {
        if (l.kind == -1) continue;
        const bool inside = l.ns >= from && l.ns <= to;
        if (l.kind == 3) {
            long& most = inside ? s.maxAgeUs : s.maxAgeOutsideUs;
            if (l.ageUs > most) most = l.ageUs;
        }
        if (inside) {
            if (l.kind == 0) ++s.ticks;
            if (l.kind == 3) ++s.forces;
            if (l.mode != kActive) {
                ++s.notActive;
                if (s.fallbackUs < 0) s.fallbackUs = static_cast<long>((l.ns - from) / 1000ull);
            }
            if (l.kind == 1 || l.kind == 2) {
                ++s.commands;
                ++(s.fallbackUs < 0 ? s.commandsBeforeFallback : s.commandsAfterFallback);
            }
        } else if (l.ns > to && s.activeAgainUs < 0) {
            if (l.mode == kActive) s.activeAgainUs = static_cast<long>((l.ns - to) / 1000ull);
            else if (l.mode == kRecovering) ++s.recoveringSeen;
        }
    }
    return s;
}

// The real pipeline under the launcher and the CPU load on the classifier's CPU. First the
// control: the same program for the same time on the same CPU one priority below the
// classifier, started by the scenario; nothing may change. Then `faultctl flood`: the launcher
// starts the load above the classifier. The classifier gets no CPU, the supervisor falls back
// by its deadline, force stays fresh and the run goes on; the load ends by itself and the same
// classifier process brings the run back to ACTIVE. The replay has a join every 5 s at which
// the supervisor leaves ACTIVE for about 0.3 s on an unloaded pipeline too (docs/qemu-timing.md),
// so the control is placed before the first join and the load after the recovery from it.
void launchStarve() {
    const std::string name = "launch-starve";
    const int cpus = static_cast<int>(_syspage_ptr->num_cpu);
    const long kLoad = static_cast<long>(control::kLoadMs), kWithin = 100;
    const long kDeadlineMs = static_cast<long>(p::deadlineTicks) * static_cast<long>(p::tickMs);
    const long kFallbackSlackMs = 150;   // one hop (50 ms) a command may be old at the load's start, and the usual 100 ms
    const sched::Entry controlRow{sched::kClassifier.priority - 1, sched::kClassifier.cpu};
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"});
    const std::string& log = l.logFile;
    const std::string windowsFile = gOut + "/" + name + ".producer.1.windows";
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0 && line.find("run=Running runId=1") != std::string::npos, "the pipeline the launcher started reaches ACTIVE in run 1",
          active1 > 0 ? lineText(line) : "no such line");
    std::string spawnLine;
    waitForLine(log, "spawn classifier 1 pid ", 0, &spawnLine);
    const long clf1 = numberAfter(spawnLine, "spawn classifier 1 pid ");
    if (active1 < 0 || clf1 <= 0) {
        check(false, "classifier 1's pid is in the launcher's log", spawnLine);
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    const std::string who1 = "classifier 1 pid " + num(clf1);
    check(cpus == 2, "the guest has the 2 CPUs the table is written for", num(cpus) + " CPU(s)");

    // ---- control: the same load one priority below the classifier ----
    printf("scenario   -- control first: cpu-load at FIFO %d on CPU %d, started by the scenario (below the classifier's %d, same CPU)\n",
           controlRow.priority, controlRow.cpu, sched::kClassifier.priority);
    sleepMs(200);
    const long controlFrom = static_cast<long>(readLines(log).size());
    const std::vector<WinLine> wins0 = readWindows(windowsFile);
    const WinCounts w0 = countWindows(wins0);
    Started control = spawnAt({"cpu-load"}, controlRow, true);
    sleepMs(100);
    checkSched("control load", control.pid, controlRow, 1, cpus, "kernel: the control load, one thread: FIFO 9, CPU 1");
    const int controlRc = waitExit(control.pid, 4000);
    const std::vector<WinLine> wins1 = readWindows(windowsFile);
    const WinCounts w1 = countWindows(wins1);
    const long controlTo = static_cast<long>(readLines(log).size());
    const LoadSaid controlSaid = loadSaid(readAll(control.outFd), control.pid);
    printf("scenario   info  %s\nscenario   info  %s\n", controlSaid.startLine.c_str(), controlSaid.endLine.c_str());
    check(controlRc == 0 && controlSaid.ended && controlSaid.elapsedMs >= kLoad && controlSaid.elapsedMs <= kLoad + kWithin,
          "control: the load ran its 2000 ms (within 100 ms) and exited 0", "exit " + num(controlRc) + ", " + num(controlSaid.elapsedMs) + " ms");
    long controlStatus = 0;
    std::string controlStatusText;
    {
        const std::vector<std::string> lines = readLines(log);
        for (long i = controlFrom; i < controlTo && i < static_cast<long>(lines.size()); ++i) {
            if (lines[static_cast<std::size_t>(i)].find("  status ") == std::string::npos) continue;
            ++controlStatus;
            controlStatusText += (controlStatusText.empty() ? "" : " | ") + lineText(lines[static_cast<std::size_t>(i)]);
        }
    }
    const bool controlQuiet = controlStatus == 0;
    check(controlQuiet, "control: no mode change and run 1 Running throughout (the launcher logs every change of run, run id or mode: no such line)",
          controlQuiet ? "no status line during the control load" : controlStatusText);
    const long controlSent = w1.sent - w0.sent;
    check(controlSent >= 30 && w1.overruns == w0.overruns && w1.opens == w0.opens,
          "control: the classifier's W lines continue (at least 30 windows sent in the 2000 ms) with no G overrun line and no new open",
          num(controlSent) + " window(s) sent, " + num(w1.overruns - w0.overruns) + " overrun line(s), " + num(w1.segments - w0.segments) +
              " segment line(s) (a join of the replay)");
    if (!controlQuiet) {
        // A finding for the owner, not something to tune away: the experiment ends here.
        printf("scenario   info  launch-starve: STOP: the control phase changed the mode; the load at 15 is not started\n");
        finishLauncher(l, SIGTERM, 3000);
        return;
    }

    // ---- the load above the classifier, through the launcher ----
    std::string joinLine;
    const long afterJoin = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 8000, &joinLine, controlTo);
    check(afterJoin > 0, "after the replay's next join the run is ACTIVE again (the load is placed after it)",
          afterJoin > 0 ? lineText(joinLine) : "no ACTIVE line in 8 s after the control");
    sleepMs(200);
    printf("scenario   -- flood requests for run 1\n");
    expectFaultctl({"flood", "2"}, "rejected: not the current run", 1, "a flood that names run 2 is rejected");
    const long before = static_cast<long>(readLines(log).size());
    expectFaultctl({"flood", "1"}, "accepted", 0, "the launcher accepts the flood in run 1");
    std::string askedLine, loadLine, schedLine;
    const long asked = waitForLine(log, "request: flood run 1 from pid ", 1000, &askedLine, before);
    const long spawned = waitForLine(log, "spawn load pid ", 1000, &loadLine, before);
    const long loadPid = numberAfter(loadLine, "spawn load pid ");
    waitForLine(log, "scheduling: load pid " + num(loadPid) + " started with FIFO priority 15, CPU 1", 500, &schedLine, before);
    check(asked > 0 && askedLine.find(": accepted") != std::string::npos && spawned > asked && loadPid > 0 && !schedLine.empty(),
          "the launcher's log has the request with its outcome, then the load's spawn line and the row it asked for: FIFO 15, CPU 1",
          spawned > 0 ? lineText(askedLine) + "; " + lineText(loadLine) + "; " + lineText(schedLine) : "no such lines");
    if (loadPid <= 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    checkSched("load", static_cast<pid_t>(loadPid), sched::kLoad, 1, cpus, "kernel: the launcher's load, one thread: FIFO 15, CPU 1");
    expectFaultctl({"flood", "1"}, "rejected: load active", 1, "a second flood during the load is rejected: load active");

    std::string endedLine, leftLine, backLine;
    const long ended = waitForLine(log, "load ended: ", 4000, &endedLine, spawned);
    const long ranMs = numberAfter(endedLine, " after ");
    check(ended > 0 && endedLine.find("load ended: exit 0 after ") != std::string::npos && ranMs >= kLoad && ranMs <= kLoad + kWithin,
          "the load ended by itself: the launcher collected it with exit 0, 2000 ms to 2100 ms after its spawn (launcher's stamps)",
          ended > 0 ? lineText(endedLine) : "no `load ended` line in 4 s");
    const long left = waitForLine(log, "  status ", 0, &leftLine, spawned, "mode=ACTIVE");
    long activeDuring = 0;
    {
        const std::vector<std::string> lines = readLines(log);
        for (long i = (left > 0 ? left : spawned); ended > 0 && i < ended - 1 && i < static_cast<long>(lines.size()); ++i)
            if (lines[static_cast<std::size_t>(i)].find("mode=ACTIVE") != std::string::npos) ++activeDuring;
    }
    const long fallbackSeen = left > 0 ? stampMs(leftLine) - stampMs(loadLine) : -1;
    check(left > spawned && ended > 0 && left < ended && leftLine.find("run=Running runId=1") != std::string::npos && activeDuring == 0 &&
              fallbackSeen <= kDeadlineMs + kFallbackSlackMs,
          "under the load the supervisor leaves ACTIVE by the command deadline (80 ms, plus 150 ms of slack), run 1 goes on, and it is not ACTIVE again before the load ends",
          left > 0 ? lineText(leftLine) + ", " + num(fallbackSeen) + " ms after the load's spawn line; " + num(activeDuring) + " ACTIVE line(s) before the load's end"
                   : "no status line without ACTIVE after the load's spawn");
    std::string recLine;
    const long back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &backLine, ended);
    const long rec = waitForLine(log, "run=Running runId=1 mode=RECOVERING", 0, &recLine, left);
    check(back > 0 && rec > 0 && rec < back, "after the load's end: RECOVERING, then ACTIVE again in run 1",
          back > 0 ? lineText(recLine) + "; " + lineText(backLine) : "not ACTIVE again in 4 s");
    long authorized = 0, loadSpawns = 0, loadStops = 0;
    for (const std::string& one : readLines(log)) {
        if (one.find("authorize producer: ") != std::string::npos) ++authorized;
        if (one.find("  spawn load ") != std::string::npos) ++loadSpawns;
        if (one.find("  stop load ") != std::string::npos) ++loadStops;
    }
    const bool ended1 = waitForLine(log, who1 + " ended", 0) > 0;
    const bool second = waitForLine(log, "spawn classifier 2", 0) > 0;
    check(!ended1 && !second && authorized == 1 && kill(static_cast<pid_t>(clf1), 0) == 0,
          "it is the same classifier: no end of classifier 1, no respawn line, one producer authorization, the pid is alive",
          std::string(ended1 ? "classifier 1 ended" : "not ended") + (second ? ", classifier 2 spawned" : ", no classifier 2") + ", " +
              num(authorized) + " authorization(s)");
    check(loadSpawns == 1 && loadStops == 0 && kill(static_cast<pid_t>(loadPid), 0) == -1,
          "the launcher sent the load no signal: one spawn line, no stop line for it, and its pid is gone",
          num(loadSpawns) + " spawn line(s), " + num(loadStops) + " stop line(s) for the load");
    const WinCounts w2 = countWindows(readWindows(windowsFile));

    sleepMs(300);
    const int rc = finishLauncher(l, SIGTERM, 3000);
    check(rc == 0, "SIGTERM: the launcher stops the pipeline and exits 0", "exit " + num(rc));
    const bool noFail = waitForLine(log, "run=Failed", 0) == -1 && waitForLine(log, "runId=2", 0) == -1;
    check(noFail, "run 1 never failed (no stale force) and no second run was started", noFail ? "run 1 only" : "a failed run or run 2 is in the log");

    // ---- the supervisor's own records, now written ----
    const LoadSaid said = loadSaid(capturedSoFar(), loadPid);
    printf("scenario   info  %s\nscenario   info  %s\n", said.startLine.c_str(), said.endLine.c_str());
    check(said.started && said.ended && said.policy == "FIFO" && said.priority == sched::kLoad.priority &&
              said.runMask == (1ul << sched::kLoad.cpu) && said.elapsedMs >= kLoad && said.elapsedMs <= kLoad + kWithin,
          "the load's own lines: FIFO 15 on CPU 1, and its end line says 2000 ms within 100 ms", said.startLine + " | " + said.endLine);
    const RunLog runLog = readRunLog(gOut + "/" + name);
    check(runLog.ok && runLog.runs == 1, "the supervisor's step log and its measurement record are complete, one run",
          runLog.ok ? num(runLog.runs) + " run(s), " + num(static_cast<long>(runLog.lines.size())) + " line(s)" : runLog.why);
    if (!runLog.ok || !said.started || !said.ended || !controlSaid.started || !controlSaid.ended) return;
    const Span c = spanOf(runLog, controlSaid.startNs, controlSaid.endNs);
    const Span f = spanOf(runLog, said.startNs, said.endNs);
    const long wantTicks = kLoad / static_cast<long>(p::tickMs);
    check(c.notActive == 0 && c.commands >= 30,
          "step log, control load: ACTIVE after every input from its start to its end, at least 30 commands taken",
          num(c.notActive) + " input(s) with another mode, " + num(c.commands) + " command(s), " + num(c.ticks) + " tick(s)");
    check(f.fallbackUs >= 0 && f.fallbackUs <= (kDeadlineMs + kFallbackSlackMs) * 1000 && f.commandsAfterFallback == 0,
          "step log, load at 15: the mode leaves ACTIVE within 230 ms of the load's start, and no command arrives from then to the load's end",
          f.fallbackUs >= 0 ? "fallback " + num(f.fallbackUs) + " us after the load's start; commands in the load's time: " + num(f.commandsBeforeFallback) +
                                  " before the fallback, " + num(f.commandsAfterFallback) + " after"
                            : "ACTIVE throughout the load");
    check(f.ticks >= wantTicks - 3 && f.ticks <= wantTicks + 3 && c.ticks >= wantTicks - 3 && c.ticks <= wantTicks + 3,
          "step log: ticks keep their count under the load: 200 (within 3) in its 2000 ms, as under the control load",
          num(f.ticks) + " tick(s) under the load at 15, " + num(c.ticks) + " under the control load");
    check(f.forces >= wantTicks - 5 && f.maxAgeUs >= 0 && f.maxAgeUs < static_cast<long>(p::forceMaxAgeMs) * 1000,
          "step log: force stays fresh under the load: its samples keep arriving and none is as old as forceMaxAgeMs",
          num(f.forces) + " force sample(s), largest age " + num(f.maxAgeUs) + " us");
    check(f.activeAgainUs >= 0 && f.recoveringSeen > 0, "step log: after the load's end the mode goes through RECOVERING to ACTIVE",
          f.activeAgainUs >= 0 ? "ACTIVE " + num(f.activeAgainUs) + " us after the load's end" : "not ACTIVE again in the log");
    check(w2.overruns - w1.overruns >= 1 && w2.sent > w1.sent,
          "the classifier's own record: after the starvation an overrun line (hops it lost), then windows again",
          num(w2.overruns - w1.overruns) + " overrun line(s), " + num(w2.sent - w1.sent) + " window(s) sent since the control");
    printf("scenario   info  launch-starve: load start -> fallback %ld us (step log); load length %ld ms (its own clock);"
           " load end -> ACTIVE %ld us (step log), recorded, not required (QEMU guest times)\n",
           f.fallbackUs, said.elapsedMs, f.activeAgainUs);
    long restAgeUs = -1;
    for (const LogLine& one : runLog.lines) {
        const bool inControl = one.ns >= controlSaid.startNs && one.ns <= controlSaid.endNs;
        const bool inLoad = one.ns >= said.startNs && one.ns <= said.endNs;
        if (one.kind == 3 && !inControl && !inLoad && one.ageUs > restAgeUs) restAgeUs = one.ageUs;
    }
    printf("scenario   info  launch-starve: largest force age: %ld us under the load at 15, %ld us under the control load at 9,"
           " %ld us in the rest of this run; baseline of docs/qemu-timing.md: 1538 us largest in 5 runs of 120 s (QEMU guest times)\n",
           f.maxAgeUs, c.maxAgeUs, restAgeUs);

    // The window the classifier held through the load: the command it sent from it afterwards.
    const ExpiredSeen e = expiredAfterGap(name, 1, kLoad, "the load");
    const long limitUs = static_cast<long>(p::receiptMaxAgeMs) * 1000;
    if (e.rejectedNs != 0) {
        const long afterEndUs = e.rejectedNs > said.endNs ? static_cast<long>((e.rejectedNs - said.endNs) / 1000ull)
                                                           : -static_cast<long>((said.endNs - e.rejectedNs) / 1000ull);
        check(e.rejectedNs > said.endNs, "step log: the rejected command's stamp is after the load's own end",
              num(afterEndUs) + " us after the end stamp of the load's own end line");
        printf("scenario   info  launch-starve: the expired command (seq %ld, window age %ld us at the send) was taken %ld us after the"
               " load's own end (step log stamp against the load's end line; QEMU guest times)\n",
               e.seq, e.ageUs, afterEndUs);
    } else {
        check(false, "step log: the rejected command's stamp is after the load's own end", "no single rejected line in the step log");
    }
    long controlOld = 0, controlRejected = 0, controlWindows = 0;
    {
        const std::vector<WinLine> all = readWindows(windowsFile);
        for (std::size_t i = wins0.size(); i < wins1.size() && i < all.size(); ++i) {
            if (all[i].kind != 'W' || all[i].flat) continue;
            ++controlWindows;
            if (static_cast<long>(all[i].ageUs) > limitUs) ++controlOld;
        }
        for (const LogLine& one : runLog.lines)
            if (one.kind == 2 && one.ns >= controlSaid.startNs && one.ns <= controlSaid.endNs) ++controlRejected;
    }
    check(controlOld == 0 && controlRejected == 0 && controlWindows >= 30,
          "control load: no window older than receiptMaxAgeMs at its send and no rejected command in the step log",
          num(controlOld) + " old window(s) of " + num(controlWindows) + " sent, " + num(controlRejected) + " rejected line(s)");
}

// ---- the EMG stream under starvation: measurement arms, not part of `all` -----------------

// One thread of another process as the kernel reports it, read every 5 ms by a thread of this
// program at FIFO 35 on CPU 0: above hand-sim and the load, below the supervisor, and not on
// the classifier's CPU. It asks the process manager only; the watched process gets no message.
struct WatchSample {
    unsigned long long ns;
    int state;
    int priority;
    unsigned long long cyclesBefore, cyclesAfter;   // ClockCycles() around the request, the kernel trace's clock
};

struct Watch {
    pid_t pid = -1;
    volatile bool stop = false;
    bool applied = false;        // the watcher got its own priority and CPU
    std::string why;
    std::vector<WatchSample> samples;
    pthread_t thread{};
};

constexpr long kWatchPeriodMs = 5;
constexpr int kWatchPriority = 35;
constexpr std::size_t kWatchMax = 4000;

unsigned long long monotonicNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<unsigned long long>(ts.tv_sec) * 1000000000ull + static_cast<unsigned long long>(ts.tv_nsec);
}

void* watchMain(void* arg) {
    Watch& w = *static_cast<Watch*>(arg);
    unsigned masks[3] = {1, 0x1, 0x1};   // size in words, run mask and inherit mask: CPU 0
    sched_param sp{};
    sp.sched_priority = kWatchPriority;
    const int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    w.applied = ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, masks) != -1 && rc == 0;
    char path[40];
    snprintf(path, sizeof path, "/proc/%d/as", static_cast<int>(w.pid));
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        w.why = std::string(path) + ": " + strerror(errno);
        return nullptr;
    }
    timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!w.stop && w.samples.size() < kWatchMax) {
        procfs_status st{};
        st.tid = 1;
        const unsigned long long cyclesBefore = ClockCycles();
        if (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, nullptr) == EOK && st.tid == 1) {
            const unsigned long long cyclesAfter = ClockCycles();
            w.samples.push_back({monotonicNs(), static_cast<int>(st.state), static_cast<int>(st.priority), cyclesBefore, cyclesAfter});
        }
        next.tv_nsec += kWatchPeriodMs * 1000000L;
        if (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            ++next.tv_sec;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr);
    }
    close(fd);
    return nullptr;
}

const char* stateName(int state) {
    switch (state) {
        case STATE_RUNNING: return "RUNNING";
        case STATE_READY: return "READY";
        case STATE_RECEIVE: return "RECEIVE";
        case STATE_SEND: return "SEND";
        case STATE_REPLY: return "REPLY";
        case STATE_NANOSLEEP: return "NANOSLEEP";
        case STATE_MUTEX: return "MUTEX";
        case STATE_CONDVAR: return "CONDVAR";
        case STATE_SIGWAITINFO: return "SIGWAITINFO";
        case STATE_STOPPED: return "STOPPED";
    }
    return "OTHER";
}

// One run of one arm of `make starve-emg` (docs/scheduling.md, "Starvation experiment"):
//   A  the pipeline as it is, `faultctl flood` (the load at 15 on the classifier's CPU);
//   B  additionally emg_reader at FIFO 9 on CPU 0, reading all the time: emg-resmgr serves each
//      of its reads on CPU 1 at 9, below the load;
//   C  as B, with the load at 9, started by the scenario (the control).
// It measures and prints; the only checks are that the run could be made at all. The last line
// is `starve-emg result ...`, one per run, which qnx/run-scenarios.sh collects.
//
// `trace` (scenario starve-emg-trace, `make starve-trace`, docs/trace.md "The lift under the
// load"): the same arm with one kernel-trace capture inside the load: tracelogger is started
// 300 ms after the load's start and told to stop 600 ms after its file appeared. Not the
// whole load: tracelogger empties each CPU's buffers with a thread of its own on that CPU, and
// the one on CPU 1 does not run under the load, so CPU 1 has its 8 kernel buffers and no
// more until the load ends (a capture around the whole load lost 5440 events there).
// tracelogger is started at FIFO 10 on CPU 0 and writes to /dev/shmem; it exits when its
// CPU 1 thread has run, after the load. The scenario also writes <name>.pids (who is who in
// the capture) and <name>.watch (the watcher's samples with ClockCycles() around each, for
// the cross-check).
constexpr long kTraceAfterLoadStartMs = 300;
constexpr long kTraceWindowMs = 600;
void starveEmg(char arm, bool trace = false) {
    const std::string name = trace ? std::string("starve-emg-trace") : std::string("starve-emg-") + static_cast<char>(arm - 'A' + 'a');
    const sched::Entry belowRow{sched::kClassifier.priority - 1, sched::kClassifier.cpu};
    const sched::Entry readerRow{sched::kClassifier.priority - 1, sched::kSupervisor.cpu};
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"});
    const std::string& log = l.logFile;
    std::string line, emgLine;
    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    waitForLine(log, "scheduling: emg-resmgr pid ", 0, &emgLine);
    const long emg = numberAfter(emgLine, "scheduling: emg-resmgr pid ");
    check(active1 > 0 && emg > 0, "the pipeline the launcher started reaches ACTIVE", active1 > 0 ? lineText(line) : "no such line");
    if (active1 < 0 || emg <= 0) {
        finishLauncher(l, SIGTERM, 3000);
        printf("starve-emg result arm=%c made=0\n", arm);
        return;
    }
    Started reader;
    const std::string hopsFile = gOut + "/" + name + ".reader.1.hops";
    if (arm != 'A') {
        reader = spawnAt({"emg_reader", "-r", hopsFile}, readerRow, false);
        printf("scenario   -- emg_reader pid %d at FIFO %d on CPU %d reads /dev/emg all the time\n", static_cast<int>(reader.pid),
               readerRow.priority, readerRow.cpu);
    }
    sleepMs(300);
    Watch w;
    w.pid = static_cast<pid_t>(emg);
    w.samples.reserve(kWatchMax);
    pthread_create(&w.thread, nullptr, watchMain, &w);
    sleepMs(100);
    Started tracer;
    const std::string traceFile = "/dev/shmem/" + name + ".kev";

    LoadSaid said;
    long loadPid = -1;
    if (arm == 'C') {
        printf("scenario   -- control: cpu-load at FIFO %d on CPU %d, started by the scenario\n", belowRow.priority, belowRow.cpu);
        Started c = spawnAt({"cpu-load"}, belowRow, true);
        loadPid = c.pid;
        waitExit(c.pid, 4000);
        said = loadSaid(readAll(c.outFd), c.pid);
    } else {
        const long before = static_cast<long>(readLines(log).size());
        std::string answer, loadLine;
        faultctl({"flood", "1"}, answer);
        waitForLine(log, "spawn load pid ", 1000, &loadLine, before);
        loadPid = numberAfter(loadLine, "spawn load pid ");
        if (trace) {
            sleepMs(kTraceAfterLoadStartMs);
            const sched::Entry tracerRow{sched::kClassifier.priority, sched::kSupervisor.cpu};
            tracer = spawnAt({"/system/bin/tracelogger", "-w", "-n", "0", "-f", traceFile}, tracerRow, false);
            printf("scenario   -- tracelogger pid %d at FIFO %d on CPU %d writes %s\n", static_cast<int>(tracer.pid), tracerRow.priority,
                   tracerRow.cpu, traceFile.c_str());
            for (int i = 0; i < 200 && access(traceFile.c_str(), F_OK) != 0; ++i) sleepMs(10);
            sleepMs(kTraceWindowMs);
            kill(tracer.pid, SIGTERM);
        }
        waitForLine(log, "load ended: ", 4000, nullptr, before);
        sleepMs(20);
        said = loadSaid(capturedSoFar(), loadPid);
    }
    sleepMs(300);
    if (trace) {
        const int tracerRc = waitExit(tracer.pid, 5000);
        struct stat ts{};
        const bool have = stat(traceFile.c_str(), &ts) == 0;
        check(tracerRc == 0 && have, "tracelogger stopped and wrote the capture",
              "exit " + num(tracerRc) + ", " + (have ? num(static_cast<long>(ts.st_size)) + " bytes" : std::string("no file")));
        std::string clfLine;
        waitForLine(log, "spawn classifier 1 pid ", 0, &clfLine);
        if (FILE* f = fopen((gOut + "/" + name + ".pids").c_str(), "w")) {
            fprintf(f, "emg-resmgr %ld -\nemg_reader %d -\ncpu-load %ld -\nclassifier %ld -\ntracelogger %d -\nscenario %d -\n", emg,
                    static_cast<int>(reader.pid), loadPid, numberAfter(clfLine, "spawn classifier 1 pid "), static_cast<int>(tracer.pid),
                    static_cast<int>(getpid()));
            fclose(f);
        }
    }
    w.stop = true;
    pthread_join(w.thread, nullptr);
    if (trace) {
        // S cyclesBefore cyclesAfter state priority: every sample, the load's window is the reader's to find.
        if (FILE* f = fopen((gOut + "/" + name + ".watch").c_str(), "w")) {
            for (const WatchSample& s : w.samples) fprintf(f, "S %llu %llu %s %d\n", s.cyclesBefore, s.cyclesAfter, stateName(s.state), s.priority);
            fclose(f);
        }
    }
    sleepMs(900);   // the classifier's way back, for its record
    if (reader.pid != -1) {
        stopChild(reader.pid);
        if (FILE* f = fopen(hopsFile.c_str(), "a")) {
            fputs("K\n", f);
            fclose(f);
        }
    }
    const bool failed = waitForLine(log, "run=Failed", 0) > 0;
    const int rc = finishLauncher(l, SIGTERM, 3000);
    check(said.started && said.ended && w.why.empty() && w.applied && !w.samples.empty(),
          "the load ran and ended by itself, and the watcher read emg-resmgr's thread at FIFO 35 on CPU 0",
          said.started ? said.startLine + " | " + said.endLine + "; " + num(static_cast<long>(w.samples.size())) + " sample(s)" + (w.why.empty() ? "" : "; " + w.why)
                       : "no start line of the load");
    if (!said.started || !said.ended) {
        printf("starve-emg result arm=%c made=0\n", arm);
        return;
    }
    const unsigned long long from = said.startNs, to = said.endNs;

    // emg-resmgr's thread during the load: every (state, priority) the watcher saw, and the
    // longest unbroken row of READY samples (from its first sample to the first sample after it).
    struct Seen {
        int state, priority;
        long count;
    };
    std::vector<Seen> seen;
    long inLoad = 0, readySamples = 0, longestReadyUs = 0, longestReadyPriority = -1, largestSampleGapUs = 0;
    long rowStart = -1;
    int rowPriority = -1;
    unsigned long long prevNs = 0;
    for (std::size_t i = 0; i < w.samples.size(); ++i) {
        const WatchSample& s = w.samples[i];
        if (s.ns < from || s.ns > to) {
            if (rowStart >= 0 && s.ns > to) {   // a row that reached the load's end
                const long us = static_cast<long>((to - w.samples[static_cast<std::size_t>(rowStart)].ns) / 1000ull);
                if (us > longestReadyUs) longestReadyUs = us, longestReadyPriority = rowPriority;
                rowStart = -1;
            }
            continue;
        }
        ++inLoad;
        if (prevNs != 0 && static_cast<long>((s.ns - prevNs) / 1000ull) > largestSampleGapUs) largestSampleGapUs = static_cast<long>((s.ns - prevNs) / 1000ull);
        prevNs = s.ns;
        bool known = false;
        for (Seen& v : seen) {
            if (v.state != s.state || v.priority != s.priority) continue;
            ++v.count;
            known = true;
        }
        if (!known) seen.push_back({s.state, s.priority, 1});
        if (s.state == STATE_READY) {
            ++readySamples;
            if (rowStart < 0) rowStart = static_cast<long>(i), rowPriority = s.priority;
            if (s.priority < rowPriority) rowPriority = s.priority;
        } else if (rowStart >= 0) {
            const long us = static_cast<long>((s.ns - w.samples[static_cast<std::size_t>(rowStart)].ns) / 1000ull);
            if (us > longestReadyUs) longestReadyUs = us, longestReadyPriority = rowPriority;
            rowStart = -1;
        }
    }
    std::string seenText;
    for (const Seen& v : seen) seenText += (seenText.empty() ? "" : ",") + std::string(stateName(v.state)) + "@" + num(v.priority) + ":" + num(v.count);
    if (seenText.empty()) seenText = "none";

    // The reader's hops: gaps between consecutive completedNs, hops it lost, and whether the
    // hop numbers are contiguous again from 300 ms after the load's end.
    long hops = 0, hopsInLoad = 0, gapInUs = -1, gapOutUs = -1, lost = -1, lostInLoad = -1, headOk = -1;
    if (reader.pid != -1) {
        const Hops h = readHops(hopsFile);
        hops = static_cast<long>(h.hops.size());
        if (hops > 1) {
            lost = static_cast<long>(h.hops.back().overruns) - static_cast<long>(h.hops.front().overruns);
            headOk = 1;
            long overBefore = -1, overAfter = -1;
            for (std::size_t i = 0; i < h.hops.size(); ++i) {
                const HopLine& cur = h.hops[i];
                const bool inside = cur.completedNs >= from && cur.completedNs <= to + 100000000ull;
                if (inside) ++hopsInLoad;
                if (cur.completedNs < from) overBefore = static_cast<long>(cur.overruns);
                if (cur.completedNs <= to + 300000000ull) overAfter = static_cast<long>(cur.overruns);
                if (i == 0) continue;
                const HopLine& prev = h.hops[i - 1];
                const long gap = static_cast<long>((cur.completedNs - prev.completedNs) / 1000ull);
                long& most = inside ? gapInUs : gapOutUs;
                if (gap > most) most = gap;
                if (prev.completedNs > to + 300000000ull && cur.hop != prev.hop + 1) headOk = 0;
            }
            if (overBefore >= 0 && overAfter >= 0) lostInLoad = overAfter - overBefore;
        }
    }

    // The classifier's own record and the supervisor's.
    const std::vector<WinLine> wins = readWindows(gOut + "/" + name + ".producer.1.windows");
    const WinCounts wc = countWindows(wins);
    long lastHopBefore = -1, overrunHop = -1;
    for (const WinLine& one : wins) {
        if (one.kind == 'G' && one.overrun && overrunHop < 0) overrunHop = static_cast<long>(one.a);
        if (one.kind == 'W' && overrunHop < 0) lastHopBefore = static_cast<long>(one.lastHop);
    }
    const RunLog runLog = readRunLog(gOut + "/" + name);
    Span f;
    if (runLog.ok) f = spanOf(runLog, from, to);
    printf("scenario   info  %s: emg-resmgr tid 1 during the load, %ld samples %ld ms apart: %s; longest READY row %ld us at priority %d (QEMU guest times)\n",
           name.c_str(), inLoad, kWatchPeriodMs, seenText.c_str(), longestReadyUs, static_cast<int>(longestReadyPriority));
    printf("starve-emg result arm=%c made=1 load_priority=%ld load_ms=%ld samples=%ld sample_gap_max_us=%ld seen=%s ready_samples=%ld"
           " ready_longest_us=%ld ready_priority=%ld reader_hops=%ld reader_hops_in_load=%ld gap_max_in_load_us=%ld gap_max_outside_us=%ld"
           " reader_lost=%ld reader_lost_by_load_end=%ld head_ok=%ld clf_overrun_lines=%ld clf_last_hop_before=%ld clf_overrun_hop=%ld"
           " clf_windows_sent=%ld log_ok=%d fallback_us=%ld commands_after_fallback=%ld ticks_in_load=%ld force_in_load=%ld"
           " force_age_max_in_load_us=%ld active_again_us=%ld run_failed=%d launcher_exit=%d\n",
           arm, said.priority, said.elapsedMs, inLoad, largestSampleGapUs, seenText.c_str(), readySamples, longestReadyUs, longestReadyPriority, hops,
           hopsInLoad, gapInUs, gapOutUs, lost, lostInLoad, headOk, wc.overruns, lastHopBefore, overrunHop, wc.sent, runLog.ok ? 1 : 0, f.fallbackUs,
           f.commandsAfterFallback, f.ticks, f.forces, f.maxAgeUs, f.activeAgainUs, failed ? 1 : 0, rc);
}

// ---- source receipts on the target --------------------------------------------------------

// A producer's own record (producer -r, with -R): its answers and its registrations, in order.
struct SentAnswer {
    long seq = 0;
    std::string outcome;  // refused, norun, run
    long run = 0;
    long reply = -1;      // with outcome run
    long admission = -1;  // with outcome run, from a producer started with -R
};
struct SentRegistration {
    std::string result;   // refused, or the msg::Registered number
    unsigned long long id = 0;
};
struct SentRecord {
    std::vector<SentAnswer> answers;
    std::vector<SentRegistration> registrations;
};

SentRecord readSent(const std::string& path) {
    SentRecord rec;
    for (const std::string& line : readLines(path)) {
        char outcome[16] = "", result[16] = "";
        SentAnswer a;
        SentRegistration g;
        long n = 0;
        const int got = sscanf(line.c_str(), "A %ld %15s %ld %ld %ld", &a.seq, outcome, &a.run, &a.reply, &a.admission);
        if (got >= 3) {
            a.outcome = outcome;
            rec.answers.push_back(a);
        } else if (sscanf(line.c_str(), "H %ld %15s %llu", &n, result, &g.id) == 3) {
            g.result = result;
            rec.registrations.push_back(g);
        }
    }
    return rec;
}

// Answers [from, from + count) of a record: true if every one is a `run` answer with this
// admission and, when `reply` is not -1, this step reply. `seen` gets the answers as text.
bool answersAre(const SentRecord& rec, std::size_t from, std::size_t count, msg::Admission admission, long reply,
                std::string& seen) {
    bool ok = from + count <= rec.answers.size();
    long other = 0;
    std::string first;
    for (std::size_t i = from; i < from + count && i < rec.answers.size(); ++i) {
        const SentAnswer& a = rec.answers[i];
        const bool good = a.outcome == "run" && a.admission == static_cast<long>(admission) && (reply == -1 || a.reply == reply);
        if (good) continue;
        ok = false;
        if (other++ == 0)
            first = "seq " + num(a.seq) + " " + a.outcome + ", reply " + num(a.reply) + ", admission " + num(a.admission);
    }
    if (from + count > rec.answers.size()) {
        seen = "the record has " + num(static_cast<long>(rec.answers.size())) + " answer(s), " +
               num(static_cast<long>(from + count)) + " expected";
    } else if (other != 0) {
        seen = num(other) + " of " + num(static_cast<long>(count)) + " differ, first: " + first;
    } else {
        const SentAnswer& a = rec.answers[from];
        seen = num(static_cast<long>(count)) + " answer(s) from seq " + num(a.seq) + ": admission " +
               num(static_cast<long>(admission)) + (count == 1 || reply != -1 ? ", reply " + num(a.reply) : "");
    }
    return ok;
}

std::string registrationText(const SentRecord& rec, std::size_t from, std::size_t count) {
    std::string out;
    for (std::size_t i = from; i < from + count && i < rec.registrations.size(); ++i)
        out += (out.empty() ? "" : ", ") + rec.registrations[i].result + " (id " + num(static_cast<long>(rec.registrations[i].id)) + ")";
    return out.empty() ? "no such registration in the record" : out;
}

// The command a classifier sends from the window it held through a gap in its own running (a
// freeze by the launcher, or the CPU load above it): by then the window is older than
// receiptMaxAgeMs, so its receipt is refused as Expired and the command is the input
// `rejected` (kind 2), which changes nothing (Lean: rejected_gives_nothing). Read from
// classifier 1's records (the one that sat through the gap), every classifier's answers and
// the supervisor's step log, all complete: call after the launcher has ended.
//
// "After the fallback" in the step log is read from the rejected line backwards: the lines
// before it whose mode is not ACTIVE, back to the last ACTIVE one, are the fallback the gap
// caused; no command line, taken or rejected, may lie among them. (The first line of the whole
// log that is not ACTIVE is the power-on state, and the replay's joins leave ACTIVE too.)
//
// A second old window or a second rejected line fails the check. Whether that was a guest
// stall is read from the ticks: the largest spacing of the run's tick lines is printed.
ExpiredSeen expiredAfterGap(const std::string& name, int classifiers, long gapMs, const char* gap) {
    ExpiredSeen e;
    const long limitUs = static_cast<long>(p::receiptMaxAgeMs) * 1000;
    const std::string base = gOut + "/" + name + ".producer.";
    const std::string after = std::string(" after ") + gap;

    long old = 0;
    std::string olds;
    for (const WinLine& w : readWindows(base + "1.windows")) {
        if (w.kind != 'W' || w.flat || static_cast<long>(w.ageUs) <= limitUs) continue;
        if (++old == 1) {
            e.seq = w.seq;
            e.ageUs = static_cast<long>(w.ageUs);
        }
        olds += (olds.empty() ? "" : "; ") + ("seq " + num(w.seq) + ", hops " + num(static_cast<long>(w.a)) + ".." +
                                               num(static_cast<long>(w.lastHop)) + ", age " + num(static_cast<long>(w.ageUs)) + " us");
    }
    const bool oneOld = old == 1 && e.ageUs >= (gapMs - 100) * 1000;
    check(oneOld,
          ("classifier 1 sent exactly one window older than receiptMaxAgeMs (" + num(static_cast<long>(p::receiptMaxAgeMs)) +
           " ms), and it is at least " + num(gapMs - 100) + " ms old: the one it held through " + gap)
              .c_str(),
          old == 0 ? "not shown: no such window in its record" : num(old) + " such window(s): " + olds);

    bool expired = false;
    long others = 0, otherNotAdmitted = 0;
    std::string answer = "no answer for that seq in its record", firstOther;
    for (int n = 1; n <= classifiers; ++n) {
        const SentRecord rec = readSent(base + num(n) + ".sent");
        for (const SentAnswer& a : rec.answers) {
            const std::string text = "A " + num(a.seq) + " " + a.outcome + " " + num(a.run) + " " + num(a.reply) + " " + num(a.admission);
            if (n == 1 && old >= 1 && a.seq == e.seq) {
                expired = a.outcome == "run" && a.run == 1 && a.reply == 3 && a.admission == static_cast<long>(msg::Admission::Expired);
                answer = text;
                continue;
            }
            if (a.outcome != "run") continue;
            ++others;
            if (a.admission != static_cast<long>(msg::Admission::Admitted) && otherNotAdmitted++ == 0)
                firstOther = "classifier " + num(n) + ": " + text;
        }
    }
    check(old >= 1 && expired, ("the command from that window is answered `run 1 3 5`: reply Rejected, admission Expired" + after).c_str(), answer);
    check(others > 0 && otherNotAdmitted == 0, "every other in-run answer of this scenario's classifiers has admission 1 (Admitted)",
          num(others) + " other answer(s), " + num(otherNotAdmitted) + " not admitted" + (firstOther.empty() ? "" : ", first: " + firstOther));

    const RunLog log = readRunLog(gOut + "/" + name);
    if (!log.ok) {
        check(false, "step log: exactly one rejected command, after the fallback, and it changes nothing", log.why);
        return e;
    }
    long rejected = 0, maxTickUs = 0;
    std::size_t at = 0;
    unsigned long long lastTick = 0;
    for (std::size_t i = 0; i < log.lines.size(); ++i) {
        const LogLine& l = log.lines[i];
        if (l.kind == -1) lastTick = 0;
        if (l.kind == 2 && ++rejected == 1) at = i;
        if (l.kind != 0) continue;
        if (lastTick != 0 && static_cast<long>((l.ns - lastTick) / 1000ull) > maxTickUs) maxTickUs = static_cast<long>((l.ns - lastTick) / 1000ull);
        lastTick = l.ns;
    }
    printf("scenario   info  %s: largest spacing of the step log's tick lines %ld us (tickMs %ld; a guest stall shows here)\n", name.c_str(),
           maxTickUs, static_cast<long>(p::tickMs));
    if (rejected != 1) {
        check(false, "step log: exactly one rejected command, after the fallback, and it changes nothing",
              num(rejected) + " rejected line(s) in the step log");
        return e;
    }
    e.rejectedNs = log.lines[at].ns;
    // Backwards: the lines of the fallback, then the last ACTIVE line.
    long fallbackLines = 0, commandsBetween = 0;
    std::size_t k = at;
    while (k > 0 && log.lines[k - 1].kind != -1 && log.lines[k - 1].mode != kActive) {
        --k;
        ++fallbackLines;
        if (log.lines[k].kind == 1 || log.lines[k].kind == 2) ++commandsBetween;
    }
    const bool wasActive = k > 0 && log.lines[k - 1].kind != -1 && log.lines[k - 1].mode == kActive;
    const long fallbackUs = fallbackLines > 0 ? static_cast<long>((log.lines[at].ns - log.lines[k].ns) / 1000ull) : -1;
    const int modeAfter = log.lines[at].mode;
    // Forwards: command lines until the mode is ACTIVE again.
    long commandsUntilActive = 0;
    bool activeAgain = false;
    for (std::size_t i = at + 1; i < log.lines.size() && log.lines[i].kind != -1; ++i) {
        if (log.lines[i].kind == 1) ++commandsUntilActive;
        if (log.lines[i].mode == kActive) {
            activeAgain = true;
            break;
        }
    }
    const bool nothing = wasActive && fallbackLines > 0 && commandsBetween == 0 && modeAfter != kActive && modeAfter != kRecovering &&
                         activeAgain && commandsUntilActive > 0;
    check(nothing,
          "step log: exactly one rejected command; it follows the fallback with no command line between, the mode after it is neither ACTIVE nor RECOVERING, and ACTIVE returns only after later command lines",
          std::string(wasActive ? "ACTIVE, then " : "no ACTIVE line before, ") + num(fallbackLines) + " line(s) not ACTIVE (" + num(fallbackUs) +
              " us) with " + num(commandsBetween) + " command line(s), then the rejected line: mode " +
              (modeAfter >= 0 && modeAfter < 4 ? kModeNames[modeAfter] : "?") + "; " + num(commandsUntilActive) + " command line(s) until " +
              (activeAgain ? "ACTIVE again" : "the end of the run, never ACTIVE again"));
    e.shown = oneOld && expired && nothing;
    printf("scenario   info  %s: the command%s: seq %ld, window age at the send %ld us, answered %s; receiptMaxAgeMs %ld (QEMU guest times)\n",
           name.c_str(), after.c_str(), e.seq, e.ageUs, answer.c_str(), static_cast<long>(p::receiptMaxAgeMs));
    return e;
}

// A scripted producer that registers windows (producer -R). `bothRoles`: this program names
// its pid as the producer and as the source, the one arrangement in which the supervisor
// stores what a single process registers. Without it the producer is named in no role.
pid_t startReceiptProducer(const std::vector<std::string>& segments, bool bothRoles, std::string* file) {
    *file = reportFile("producer", gProducers);
    std::vector<std::string> args = {"producer", "-R", "-d", "60", "-r", *file};
    args.insert(args.end(), segments.begin(), segments.end());
    const pid_t pid = spawn(args);
    if (bothRoles) {
        authorize(msg::Role::Producer, pid);
        authorize(msg::Role::Source, pid);
    }
    return pid;
}

// Source receipts with the requirement switched on: every answer of the registration rule
// and of the admission rule that a sender can provoke from outside, against a supervisor
// started without -u. Each producer is a finite script; its record is read after it has
// exited and each answer is checked by its place in the script.
//
// What this shows and what it does not: the scripted producer is one process named as
// producer and as source at once, so it registers the windows it then cites. The answers of
// the two rules are shown; that source and producer are independent is not (that needs
// emg-resmgr as the source). A receipt shows that a fresh window was available to the
// producer, never that a command was computed from it.
//
// Not provoked here: admission Future (6). A registration stamped after the supervisor's
// clock is not stored (case "future" below), so no stored receipt can be in the future at
// its command; that answer is checked on the host only (tests/run_control_test.cpp).
// Registered Exhausted (6) needs 2^64 registrations: host only too.
//
// The supervisor's ready line (`receipts: required`) and its closing line
// (`receipts at exit: ...`) are in the transcript; tests/check_senders.py compares the three
// counts of the closing line with the records written here.
void receipts() {
    using A = msg::Admission;
    const pid_t sup = startSupervisor("receipts", {}, true);
    msg::StatusReply s = status();
    check(s.receipts == 1, "the supervisor says receipts are required", "StatusReply.receipts " + num(s.receipts));
    const pid_t fixture = startFixture();
    expectRun("run starts on the first fresh force reading", msg::Run::Running, 500);

    // The first producer's script. Counts of the three long segments, then one command each.
    const long kFresh = 100, kNone = 30, kFreshAgain = 40;
    const long burst = static_cast<long>(p::receiptCapacity) + 1;
    const long lowConfidence = static_cast<long>(p::confFloor) - 1;
    const std::vector<std::string> script = {
        "2:" + num(kFresh) + ":20:32767:f",       // a fresh window registered and cited per command
        "2:" + num(kNone) + ":20:32767:z",        // a window registered per command, none cited
        "2:" + num(kFreshAgain) + ":20:32767:f",  // fresh again
        "2:1:20:32767:p",                         // the id of the command before, again
        "2:1:20:32767:w" + num(p::receiptMaxAgeMs + 50),  // registered, cited too late
        "2:1:20:32767:p",                         // and once more
        "2:1:20:32767:b",                         // windows A and B registered, B cited
        "2:1:20:32767:k",                         // then A
        "2:1:20:32767:e" + num(burst),            // one window more than the registry holds, the first cited
        "2:1:20:32767:i1099511627776",            // an id never issued (2^40)
        "2:1:20:" + num(lowConfidence) + ":f",    // fresh, confidence below the floor
        "2:1:20:32767:p",                         // the same id
        "r:same", "r:future", "r:pid", "r:short", // four registrations that are not stored
        "r:ok",                                   // one stored and never cited: handed to the next producer
    };
    printf("scenario   -- producer 1, named as producer and source: fresh receipts, then none, then fresh again\n");
    std::string file1, file2, file3, file4;
    const pid_t p1 = startReceiptProducer(script, true, &file1);
    expectMode("ACTIVE after the power-on streak, each command citing a fresh receipt", kActive, 1000);
    const long rose = waitFor(1500, [](const msg::StatusReply& r) { return r.lastForce > p::holdThreshold; }, &s);
    check(rose >= 0 && s.target == 2, "the grip target is set, force rises above the hold threshold",
          num(rose) + " ms, target " + num(s.target));

    const long fell = waitFor(4000, [](const msg::StatusReply& r) { return r.mode != kActive; }, &s);
    check(fell >= 0 && s.mode == kHoldSafe, "commands that cite no receipt: fallback HOLD_SAFE at the command deadline",
          fell >= 0 ? std::string(kModeNames[s.mode]) + " after " + num(fell) + " ms" : "still ACTIVE");
    sleepMs(150);
    s = status();
    check(s.mode == kHoldSafe && s.validStreak == 0 && s.activations == 1,
          "neither those commands nor their registrations refresh anything",
          std::string(kModeNames[s.mode]) + ", streak " + num(s.validStreak) + ", ticks since valid " +
              num(s.ticksSinceValid) + ", activations " + num(s.activations));

    int origin = -1;
    bool recovering = false;
    const std::uint64_t start = nowMs();
    while (nowMs() - start < 2500) {
        s = status();
        if (s.mode == kRecovering) {
            recovering = true;
            origin = s.origin;
        }
        if (s.mode == kActive) break;
        sleepMs(2);
    }
    check(recovering && s.mode == kActive && s.activations == 2, "fresh receipts again: RECOVERING, then ACTIVE",
          std::string(recovering ? "RECOVERING seen, " : "RECOVERING not seen, ") + kModeNames[s.mode] +
              ", activations " + num(s.activations) + ", origin " + num(origin));

    const int exit1 = waitExit(p1, 6000);
    const SentRecord r1 = readSent(file1);
    check(exit1 == 0 && r1.answers.size() == static_cast<std::size_t>(kFresh + kNone + kFreshAgain + 9),
          "producer 1 ran its script to the end", "exit " + num(exit1) + ", " + num(static_cast<long>(r1.answers.size())) + " answers");
    std::string seen;
    std::size_t at = 0;
    bool ok = answersAre(r1, at, kFresh, A::Admitted, -1, seen);
    check(ok, "every command citing a fresh receipt is Admitted (1)", seen);
    at += kFresh;
    ok = answersAre(r1, at, kNone, A::Missing, 3, seen);
    check(ok, "every command citing none is Missing (2), reply Rejected", seen);
    at += kNone;
    ok = answersAre(r1, at, kFreshAgain, A::Admitted, -1, seen);
    check(ok, "fresh receipts after that are Admitted (1) again", seen);
    at += kFreshAgain;
    ok = answersAre(r1, at++, 1, A::Used, 3, seen);
    check(ok, "the receipt of the command before, cited again: Used (4)", seen);
    ok = answersAre(r1, at++, 1, A::Expired, 3, seen);
    check(ok, ("a receipt cited " + num(p::receiptMaxAgeMs + 50) + " ms after its window: Expired (5)").c_str(), seen);
    ok = answersAre(r1, at++, 1, A::Used, 3, seen);
    check(ok, "the expired receipt cited once more: Used (4)", seen);
    ok = answersAre(r1, at++, 1, A::Admitted, -1, seen);
    check(ok, "windows A and B registered, B cited: Admitted (1)", seen);
    ok = answersAre(r1, at++, 1, A::NotIncreasing, 3, seen);
    check(ok, "then A, the earlier window: NotIncreasing (7)", seen);
    ok = answersAre(r1, at++, 1, A::Unknown, 3, seen);
    check(ok, ("the first of " + num(burst) + " registered windows, evicted: Unknown (3)").c_str(), seen);
    ok = answersAre(r1, at++, 1, A::Unknown, 3, seen);
    check(ok, "an id that was never issued: Unknown (3)", seen);
    ok = answersAre(r1, at++, 1, A::Admitted, 3, seen);
    check(ok, "fresh receipt, confidence below the floor: Admitted (1), rejected by step()", seen);
    ok = answersAre(r1, at++, 1, A::Used, 3, seen);
    check(ok, "that receipt was consumed by the rejected command: Used (4)", seen);

    // Registrations of producer 1: all stored up to the last five, then results 3, 4, 2, 5, 0.
    const std::size_t stored1 = static_cast<std::size_t>(kFresh + kNone + kFreshAgain + 1 + 2 + burst + 1);
    bool regsOk = r1.registrations.size() == stored1 + 5;
    long notStored = 0;
    for (std::size_t i = 0; i < stored1 && i < r1.registrations.size(); ++i)
        if (r1.registrations[i].result != "0" || r1.registrations[i].id == 0) ++notStored;
    check(regsOk && notStored == 0, "every window of the script so far was registered and given an id",
          num(static_cast<long>(r1.registrations.size())) + " registrations, " + num(notStored) + " of the first " +
              num(static_cast<long>(stored1)) + " not stored");
    const char* const wantNotStored[] = {"3", "4", "2", "5"};
    bool refusals = regsOk;
    for (std::size_t i = 0; refusals && i < 4; ++i)
        refusals = r1.registrations[stored1 + i].result == wantNotStored[i] && r1.registrations[stored1 + i].id == 0;
    check(refusals,
          "not stored, no id: the same hop again (3), a stamp 1 s ahead (4), a reader that is not the producer (2), a short message (5)",
          registrationText(r1, stored1, 4));
    const unsigned long long unused1 = regsOk ? r1.registrations[stored1 + 4].id : 0;
    check(regsOk && r1.registrations[stored1 + 4].result == "0" && unused1 != 0,
          "one more window registered and left uncited", registrationText(r1, stored1 + 4, 1));

    printf("scenario   -- producer 2, named in both roles: cites the first one's unused receipt, then its own\n");
    const long kOwn = 10;
    const pid_t p2 = startReceiptProducer(
        {"2:1:20:32767:i" + std::to_string(unused1), "2:" + num(kOwn) + ":20:32767:f", "r:ok"}, true, &file2);
    const int exit2 = waitExit(p2, 3000);
    const SentRecord r2 = readSent(file2);
    check(exit2 == 0 && r2.answers.size() == static_cast<std::size_t>(kOwn + 1) && r2.registrations.size() == static_cast<std::size_t>(kOwn + 1),
          "producer 2 ran its script to the end",
          "exit " + num(exit2) + ", " + num(static_cast<long>(r2.answers.size())) + " answers, " +
              num(static_cast<long>(r2.registrations.size())) + " registrations");
    ok = answersAre(r2, 0, 1, A::Unknown, 3, seen);
    check(ok, "a receipt registered for the earlier session: Unknown (3), deleted and not compared", seen);
    ok = answersAre(r2, 1, kOwn, A::Admitted, -1, seen);
    check(ok, "its own fresh receipts are Admitted (1)", seen);
    const unsigned long long live2 = r2.registrations.empty() ? 0 : r2.registrations.back().id;
    check(live2 != 0 && r2.registrations.back().result == "0", "it leaves one registered window uncited",
          registrationText(r2, r2.registrations.empty() ? 0 : r2.registrations.size() - 1, 1));

    printf("scenario   -- a producer named in no role: one registration, one command citing that live receipt\n");
    waitFor(500, [](const msg::StatusReply& r) { return r.mode != kActive; });
    const msg::StatusReply before = status();
    const pid_t rogue = startReceiptProducer({"r:ok", "2:1:20:32767:i" + std::to_string(live2)}, false, &file3);
    const int exit3 = waitExit(rogue, 3000);
    const SentRecord r3 = readSent(file3);
    s = status();
    check(exit3 == 0 && r3.registrations.size() == 1 && r3.registrations[0].result == "refused" &&
              r3.answers.size() == 1 && r3.answers[0].outcome == "refused",
          "its registration and its command are both refused (EPERM)",
          "exit " + num(exit3) + ", registration " + registrationText(r3, 0, 1) + ", command " +
              (r3.answers.empty() ? std::string("not in the record") : r3.answers[0].outcome));
    check(s.unauthorized - before.unauthorized == 2, "the supervisor counted two refused messages",
          num(s.unauthorized - before.unauthorized));
    check(s.mode == before.mode && s.target == before.target && s.validStreak == before.validStreak &&
              s.activations == before.activations,
          "they changed nothing",
          std::string(kModeNames[before.mode]) + " -> " + kModeNames[s.mode] + ", target " + num(before.target) + " -> " +
              num(s.target) + ", streak " + num(s.validStreak) + ", activations " + num(s.activations));

    printf("scenario   -- stop the force fixture; producer 3, named in both roles, in the failed run\n");
    stopChild(fixture);
    expectRun("the run fails without force readings", msg::Run::Failed, 500);
    const pid_t p3 = startReceiptProducer({"2:1:20:32767:f"}, true, &file4);
    const int exit4 = waitExit(p3, 3000);
    const SentRecord r4 = readSent(file4);
    check(exit4 == 0 && r4.registrations.size() == 1 && r4.registrations[0].result == "1" && r4.registrations[0].id == 0,
          "a registration without a run is not stored: NoRun (1), no id",
          "exit " + num(exit4) + ", " + registrationText(r4, 0, 1));
    check(r4.answers.size() == 1 && r4.answers[0].outcome == "norun", "its command is answered no-run",
          r4.answers.empty() ? std::string("not in the record") : r4.answers[0].outcome);
    s = status();
    check(s.run == msg::Run::Failed && s.receipts == 1, "the run stays failed, receipts stay required",
          std::string(kRunNames[static_cast<int>(s.run)]) + ", StatusReply.receipts " + num(s.receipts));
    finish(sup);
}

// ---- emg-resmgr as the source when a registration fails ------------------------------------

std::vector<std::pair<unsigned long long, unsigned long long>> readIds(const std::string& hopsFile) {
    std::vector<std::pair<unsigned long long, unsigned long long>> ids;
    for (const std::string& line : readLines(hopsFile + ".ids")) {
        unsigned long long hop = 0, id = 0;
        if (sscanf(line.c_str(), "%llu %llu", &hop, &id) == 2) ids.push_back({hop, id});
    }
    return ids;
}

// Hops [from, to) of a reader's two records (.hops and .hops.ids, same order).
struct HopSpan {
    long n = 0, nonzero = 0, gaps = 0;
    bool overrun = false, rising = true, readable = false;
    long meanUs = -1;   // mean distance of the hops' completedNs
    std::string text;
};

HopSpan hopSpan(const std::string& file, std::size_t from, std::size_t to) {
    HopSpan sp;
    const Hops h = readHops(file);
    const auto ids = readIds(file);
    if (to > ids.size() || to > h.hops.size() || from >= to) {
        sp.text = "hops " + num(static_cast<long>(from)) + " to " + num(static_cast<long>(to)) + " are not in the record (" +
                  num(static_cast<long>(ids.size())) + " id line(s))";
        return sp;
    }
    sp.readable = true;
    unsigned long long lastId = 0;
    for (std::size_t i = from; i < to; ++i) {
        ++sp.n;
        if (ids[i].first != h.hops[i].hop) sp.readable = false;
        if (ids[i].second != 0) {
            ++sp.nonzero;
            if (ids[i].second <= lastId) sp.rising = false;
            lastId = ids[i].second;
        }
        if (i > from && h.hops[i].hop != h.hops[i - 1].hop + 1) ++sp.gaps;
        if (h.hops[i].overruns != h.hops[from].overruns) sp.overrun = true;
    }
    if (sp.n > 1) sp.meanUs = static_cast<long>((h.hops[to - 1].completedNs - h.hops[from].completedNs) / 1000ull) / (sp.n - 1);
    sp.text = num(sp.n) + " hop(s) " + num(static_cast<long>(h.hops[from].hop)) + ".." + num(static_cast<long>(h.hops[to - 1].hop)) + ", " +
              num(sp.gaps) + " gap(s), " + (sp.overrun ? "overrun count changed" : "no overrun") + ", " + num(sp.nonzero) +
              " nonzero receipt id(s), mean distance " + num(sp.meanUs) + " us";
    return sp;
}

// The claim of every phase for a reader that is not held: about one hop per 50 ms for `ms`,
// consecutive, no overrun, every receipt id 0.
bool servedWithoutReceipts(const HopSpan& sp, long ms) {
    return sp.readable && sp.n >= ms / 50 - 2 && sp.n <= ms / 50 + 2 && sp.gaps == 0 && !sp.overrun && sp.nonzero == 0 &&
           sp.meanUs > 49000 && sp.meanUs < 51000;
}

// emg-resmgr's record (-r): G lines, and the H results from `from` on as counts by result.
struct SourceRecord {
    long g = 0;
    std::vector<SentRegistration> h;
};

SourceRecord readSource(const std::string& path) {
    SourceRecord r;
    for (const std::string& line : readLines(path))
        if (line.compare(0, 2, "G ") == 0) ++r.g;
    r.h = readSent(path).registrations;
    return r;
}

long resultCount(const SourceRecord& r, std::size_t from, const std::string& result) {
    long n = 0;
    for (std::size_t i = from; i < r.h.size(); ++i)
        if (r.h[i].result == result) ++n;
    return n;
}

std::string resultCounts(const SourceRecord& r, std::size_t from) {
    std::vector<std::pair<std::string, long>> counts;
    for (std::size_t i = from; i < r.h.size(); ++i) {
        bool found = false;
        for (auto& c : counts)
            if (c.first == r.h[i].result) {
                ++c.second;
                found = true;
            }
        if (!found) counts.push_back({r.h[i].result, 1});
    }
    std::string out;
    for (const auto& c : counts) out += (out.empty() ? "H results: " : ", ") + ("`" + c.first + "` x" + num(c.second));
    return out.empty() ? "no H line" : out;
}

long countText(const std::string& text, const std::string& what) {
    long n = 0;
    for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) ++n;
    return n;
}

// ---- policy-denied: what the classifier's type and user id are refused --------------------

// `rogue` (fixtures/rogue.cpp) started as the launcher starts the classifier: the type and the
// user and group id as spawn attributes, applied by the kernel. Started held (it runs nothing
// until SIGCONT), so that the scenario can read type and ids from the kernel first. Its stdout
// and stderr come back on s.outFd. Returns the error number of the failed step, 0 if started.
int spawnHeldAs(const std::vector<std::string>& args, const char* type, long id, Started& s) {
    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) return errno;
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    int rc = posix_spawnattr_setcred(&attr, static_cast<uid_t>(id), static_cast<gid_t>(id));
    if (rc == 0) rc = posix_spawnattr_setxflags(&attr, POSIX_SPAWN_SETCRED | POSIX_SPAWN_HOLD);
    // After setxflags: the library call sets the type-id flag itself (as in launcher/main.cpp).
    if (rc == 0 && secpol_posix_spawnattr_settypeid(nullptr, &attr, type, SECPOL_TYPE_NAME) != 0) rc = errno != 0 ? errno : EINVAL;
    const std::string path = gBin + "/" + args[0];
    fflush(stdout);
    if (rc == 0) rc = posix_spawn(&s.pid, path.c_str(), &fa, &attr, argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return rc;
    }
    gChildren.push_back(s.pid);
    s.outFd = fds[0];
    return 0;
}

// The newest "@status" line (launcher -s) in what was captured so far, and how many there are.
std::string lastStatusLine(long* count = nullptr) {
    const std::string captured = capturedSoFar();
    std::string last;
    long n = 0;
    for (std::size_t at = 0; at < captured.size();) {
        std::size_t end = captured.find('\n', at);
        if (end == std::string::npos) break;   // a line still being written
        if (captured.compare(at, 8, "@status ") == 0) {
            last = captured.substr(at, end - at);
            ++n;
        }
        at = end + 1;
    }
    if (count != nullptr) *count = n;
    return last;
}

// The line of `text` that starts with `prefix`, or "".
std::string lineStarting(const std::string& text, const std::string& prefix) {
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        if (text.compare(at, prefix.size(), prefix) == 0) return text.substr(at, end - at);
        at = end + 1;
    }
    return "";
}

bool endsWith(const std::string& s, const std::string& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// A process with the classifier's type and user id, beside the running pipeline, is refused a
// kill, a name, the connect to the launcher's control name and the rewind of /dev/emg; it may
// read /dev/emg (the control). Who refuses differs, and each check's text says who:
//   - kill: the kernel, because of the user id (2001 against root) with a type that has no
//     `signal` ability. Between two root processes of different types a kill is NOT refused
//     (docs/qnx-feature-check.md).
//   - name_attach and the connect to the launcher's channel: the kernel, because of the type
//     (no attach rule, no connect rule for sh_launcher_t's channel).
//   - the rewind: emg-resmgr itself (EPERM by the sender's type id), not the kernel.
//   - posix_spawn of a program only root may execute: file permissions against user 2001, not
//     the type. A program others may execute is started: every type may spawn (a limit).
// None of these reaches the supervisor: its refused count does not move.
void policyDenied() {
    const std::string name = "policy-denied";
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"}, true);
    const std::string& log = l.logFile;
    std::string line;

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0 && line.find("run=Running runId=1") != std::string::npos,
          "the pipeline the launcher started under the policy reaches ACTIVE in run 1", active1 > 0 ? lineText(line) : "no such line");
    if (active1 < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    std::uint32_t policy = 0;
    const bool havePolicy = secpol_get_policy_id(&policy) == 0 && policy != SECPOL_POLICY_ID_NO_POLICY;
    check(havePolicy, "a security policy is in force in the guest", havePolicy ? "policy id " + num(static_cast<long>(policy)) : "none");
    const TypeSeen self = kernelType(getpid());
    check(self.ok && self.typeId == 0 && self.euid == 0, "this scenario runner itself is untyped (type id 0, `default`) and root",
          self.ok ? "type id " + num(static_cast<long>(self.typeId)) + " = " + self.typeName + ", euid " + num(self.euid) : self.why);

    std::string simLine, clfLine;
    waitForLine(log, "spawn hand-sim pid ", 0, &simLine);
    waitForLine(log, "spawn classifier 1 pid ", 0, &clfLine);
    const long sim = numberAfter(simLine, "spawn hand-sim pid ");
    const long clf1 = numberAfter(clfLine, "spawn classifier 1 pid ");
    const TypeSeen clfSeen = clf1 > 0 ? kernelType(static_cast<pid_t>(clf1)) : TypeSeen{};
    const TypeSeen simBefore = sim > 0 ? kernelType(static_cast<pid_t>(sim)) : TypeSeen{};
    if (sim <= 0 || clf1 <= 0 || !clfSeen.ok || !simBefore.ok) {
        check(false, "hand-sim's and classifier 1's pids are in the launcher's log and known to the kernel", simLine + "; " + clfLine);
        finishLauncher(l, SIGTERM, 3000);
        return;
    }

    // Program A of the spawn probe: a copy of `rogue` that only root may execute. In the
    // binaries' directory, not under -o: a file in /dev/shmem keeps no execute bit at all.
    const std::string rootOnly = gBin + "/rogue-root-only";
    {
        std::string bytes;
        if (FILE* in = fopen((gBin + "/rogue").c_str(), "rb")) {
            char buf[4096];
            for (std::size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) bytes.append(buf, n);
            fclose(in);
        }
        const int fd = open(rootOnly.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0700);
        const bool wrote = fd != -1 && !bytes.empty() && write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) &&
                           fchmod(fd, 0700) == 0;
        if (fd != -1) close(fd);
        struct stat st {};
        const bool there = wrote && stat(rootOnly.c_str(), &st) == 0;
        char mode[8] = "";
        if (there) snprintf(mode, sizeof mode, "%04o", static_cast<unsigned>(st.st_mode & 07777));
        pid_t child = -1;
        std::string a0 = "rogue", a1 = "--child", a2 = "root-control";
        char* args[] = {a0.data(), a1.data(), a2.data(), nullptr};
        fflush(stdout);
        const int rc = there ? posix_spawn(&child, rootOnly.c_str(), nullptr, nullptr, args, environ) : ENOENT;
        const int ended = rc == 0 ? waitExit(child, 2000) : -1;
        check(there && (st.st_mode & 07777) == 0700 && st.st_uid == 0 && rc == 0 && ended == 0,
              "control of the spawn probe: the copy of `rogue` is mode 0700, owner root, and this runner (root) can start it",
              there ? std::string("mode ") + mode + ", owner " + num(static_cast<long>(st.st_uid)) + ", posix_spawn " +
                          (rc == 0 ? "0, exit " + num(ended) : std::string(strerror(rc)))
                    : "the copy could not be written: " + std::string(strerror(errno)));
    }

    long statusBeforeCount = 0;
    const std::string statusBefore = lastStatusLine(&statusBeforeCount);
    const long refusedBefore = numberAfter(statusBefore, "\"refused\":");
    const long linesBefore = static_cast<long>(readLines(log).size());
    const std::string attachName = "steadyhand/rogue";

    printf("scenario   -- `rogue` is started with type sh_classifier_t and user and group id %ld, held\n", kClassifierId);
    Started r;
    const int started = spawnHeldAs({"rogue", num(sim), attachName, rootOnly, gBin + "/rogue"}, "sh_classifier_t", kClassifierId, r);
    if (started != 0) {
        check(false, "the runner starts `rogue` with the classifier's type and user id as spawn attributes", strerror(started));
        unlink(rootOnly.c_str());
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    const TypeSeen seen = kernelType(r.pid);
    const bool asClassifier = seen.ok && seen.typeId != 0 && seen.typeId == clfSeen.typeId && seen.typeName == "sh_classifier_t" &&
                              seen.uid == kClassifierId && seen.euid == kClassifierId && seen.gid == kClassifierId &&
                              seen.egid == kClassifierId;
    check(asClassifier,
          "kernel: `rogue` has classifier 1's type id (sh_classifier_t) and user id and group id 2001, read before it runs",
          seen.ok ? kernelTypeText(r.pid) + ", gid " + num(seen.gid) + ", egid " + num(seen.egid) + "; classifier 1 has type id " +
                        num(static_cast<long>(clfSeen.typeId))
                  : seen.why);
    if (!asClassifier) {   // what it would be refused says nothing about the classifier's type
        kill(r.pid, SIGKILL);
        waitExit(r.pid, 1000);
        close(r.outFd);
        unlink(rootOnly.c_str());
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    kill(r.pid, SIGCONT);
    const int rogueExit = waitExit(r.pid, 3000);
    const std::string said = readAll(r.outFd);
    if (FILE* f = fopen((gOut + "/" + name + ".rogue").c_str(), "w")) {
        fputs(said.c_str(), f);
        fclose(f);
    }
    for (std::size_t at = 0; at < said.size();) {
        std::size_t end = said.find('\n', at);
        if (end == std::string::npos) end = said.size();
        printf("scenario   info  rogue: %s\n", said.substr(at, end - at).c_str());
        at = end + 1;
    }
    check(rogueExit == 0, "`rogue` made every attempt and exited 0", "exit " + num(rogueExit));

    const std::string selfLine = lineStarting(said, "self pid ");
    check(numberAfter(selfLine, "self pid ") == static_cast<long>(r.pid) && numberAfter(selfLine, " euid ") == kClassifierId &&
              numberAfter(selfLine, " type ") == static_cast<long>(seen.typeId),
          "`rogue`'s own first line names the same pid, user id and type id", selfLine.empty() ? "no such line" : selfLine);

    const std::string openLine = lineStarting(said, "open /dev/emg ");
    const std::string readLine = lineStarting(said, "read /dev/emg ");
    check(openLine == "open /dev/emg -> 0" && numberAfter(readLine, "read /dev/emg -> ") > 64 && numberAfter(readLine, " hop ") > 0 &&
              endsWith(readLine, "magic ok"),
          "control, permitted by the policy: `rogue` opens /dev/emg and reads one hop",
          openLine + "; " + (readLine.empty() ? "no read line" : readLine));

    const std::string killLine = lineStarting(said, "kill SIGTERM pid ");
    check(killLine == "kill SIGTERM pid " + num(sim) + " -> -1 Operation not permitted",
          "refused by the kernel, because of user id 2001 (not of the type alone): SIGTERM to hand-sim", killLine.empty() ? "no such line" : killLine);

    const std::string attachLine = lineStarting(said, "name_attach ");
    check(attachLine == "name_attach " + attachName + " -> -1 Permission denied",
          "refused by the kernel, because of the type (no attach rule): name_attach of a new name", attachLine.empty() ? "no such line" : attachLine);

    const std::string connectLine = lineStarting(said, "name_open ");
    check(connectLine == std::string("name_open ") + control::kLauncherName + " -> -1 Operation not permitted",
          "refused by the kernel, because of the type (no connect rule): the connect to the launcher's control name",
          connectLine.empty() ? "no such line" : connectLine);
    const int coid = name_open(control::kLauncherName, 0);
    const int coidErr = errno;
    if (coid != -1) name_close(coid);
    check(coid != -1, "control: the same connect by this untyped runner succeeds, so the name is there (nothing is sent); that is the kernel's answer to an untyped process, which needs no rule: the launcher answers a request only to faultctl's type (launch-kill-recover)",
          coid != -1 ? "name_open -> connected" : std::string("name_open -> -1 ") + strerror(coidErr));

    const std::string rewindLine = lineStarting(said, "rewind /dev/emg ");
    const std::string refusedText = "emg-resmgr: rewind refused: pid " + num(static_cast<long>(r.pid)) + " type " +
                                    num(static_cast<long>(seen.typeId)) + "\n";
    sleepMs(100);   // emg-resmgr's line comes through the launcher's pipe
    const std::string capturedNow = capturedSoFar();
    const long rewindRefusals = countText(capturedNow, "emg-resmgr: rewind refused");
    check(rewindLine == "rewind /dev/emg -> -1 Operation not permitted" && rewindRefusals == 1 && countText(capturedNow, refusedText) == 1,
          "refused by emg-resmgr itself by the sender's type id, NOT by the kernel: the rewind of /dev/emg; emg-resmgr's one line names `rogue`'s pid",
          (rewindLine.empty() ? std::string("no such line") : rewindLine) + "; " + num(rewindRefusals) + " `rewind refused` line(s) of emg-resmgr");

    const std::string spawnA = lineStarting(said, "posix_spawn " + rootOnly + " ");
    const std::string spawnB = lineStarting(said, "posix_spawn " + gBin + "/rogue ");
    check(spawnA == "posix_spawn " + rootOnly + " -> -1 Permission denied",
          "refused by file permissions for user 2001, not by the type: posix_spawn of the program only root may execute",
          spawnA.empty() ? "no such line" : spawnA);
    printf("scenario   info  LIMIT, not a check: the classifier's type and user can start any program others may execute: %s%s\n",
           spawnB.empty() ? "no such line" : spawnB.c_str(),
           countText(said, "rogue: spawned child ran: B") == 1 ? "; the child ran" : "; no line of the child");

    printf("scenario   -- afterwards: the pipeline is as it was\n");
    // Two more status lines of the launcher, so that the newest was asked for after `rogue` ended.
    const std::uint64_t waitStart = nowMs();
    long statusCount = 0;
    std::string statusAfter;
    do {
        sleepMs(20);
        statusAfter = lastStatusLine(&statusCount);
    } while (statusCount < statusBeforeCount + 2 && nowMs() - waitStart < 2000);
    sleepMs(500);
    statusAfter = lastStatusLine(&statusCount);
    const long refusedAfter = numberAfter(statusAfter, "\"refused\":");
    const bool fresh = statusCount >= statusBeforeCount + 2;
    check(fresh && statusAfter.find("\"runId\":1,\"run\":\"Running\"") != std::string::npos &&
              statusAfter.find("\"mode\":\"ACTIVE\"") != std::string::npos,
          "the supervisor is ACTIVE in run 1 (status lines newer than `rogue`'s end)",
          fresh ? statusAfter : "no newer @status line in 2 s");
    check(fresh && refusedBefore >= 0 && refusedAfter == refusedBefore,
          "the supervisor's refused count did not move: none of the refusals is the supervisor's",
          num(refusedBefore) + " before, " + num(refusedAfter) + " after");
    const TypeSeen simAfter = kernelType(static_cast<pid_t>(sim));
    check(kill(static_cast<pid_t>(sim), 0) == 0 && simAfter.ok && simAfter.typeId == simBefore.typeId && simAfter.typeName == "sh_handsim_t",
          "hand-sim is alive (signal 0 from this runner) and the pid is still the typed hand-sim", kernelTypeText(static_cast<pid_t>(sim)));

    long statusLines = 0, requests = 0, spawns = 0, ends = 0;
    const std::vector<std::string> all = readLines(log);
    for (std::size_t i = 0; i < all.size(); ++i) {
        const std::string& one = all[i];
        if (one.compare(0, 8, "launcher") != 0) continue;
        if (static_cast<long>(i) >= linesBefore && one.find("  status ") != std::string::npos) ++statusLines;
        if (one.find("  request: ") != std::string::npos) ++requests;
        if (one.find("  spawn ") != std::string::npos) ++spawns;
        if (one.find(" ended (") != std::string::npos) ++ends;
    }
    check(statusLines == 0 && requests == 0 && spawns == 4 && ends == 0,
          "the launcher's log: no change of run or mode since `rogue` was started, no request line at all, four spawns, no child ended",
          num(statusLines) + " status line(s) since, " + num(requests) + " request line(s), " + num(spawns) + " spawn line(s), " + num(ends) +
              " ended line(s)");

    // Deleted: the scenario's own root-only copy of `rogue`, so that none is left in the guest.
    unlink(rootOnly.c_str());
    const int rc = finishLauncher(l, SIGTERM, 3000);
    check(rc == 0, "SIGTERM: the launcher stops the pipeline and exits 0", "exit " + num(rc));

    // The classifier's own record: a rewind would give it a window from the start of the file again.
    long windows = 0, backwards = 0;
    unsigned long long lastSource = 0;
    for (const WinLine& w : readWindows(gOut + "/" + name + ".producer.1.windows")) {
        if (w.kind != 'W') continue;
        if (windows > 0 && w.source <= lastSource) ++backwards;
        lastSource = w.source;
        ++windows;
    }
    check(windows > 10 && backwards == 0,
          "classifier 1's windows go forward through the file only: the stream was never rewound",
          num(windows) + " window(s), " + num(backwards) + " at or before the place of the one before, last source index " +
              num(static_cast<long>(lastSource)));
    std::string exitLine;
    {
        const std::string c = capturedSoFar();
        const std::size_t at = c.find("  exit: ");
        if (at != std::string::npos) {
            const std::size_t nl = c.rfind('\n', at), from = nl == std::string::npos ? 0 : nl + 1, to = c.find('\n', at);
            exitLine = c.substr(from, (to == std::string::npos ? c.size() : to) - from);
        }
    }
    check(exitLine.find(" 0 refused messages") != std::string::npos, "the supervisor's exit line: 0 refused messages in the whole run",
          exitLine.empty() ? "no exit line" : exitLine);
}

// ---- launch-all-faults: the six fault names of the plan, one launcher run --------------------

// Waits until classifier `windowsFile`'s newest window lies 1.0 s to 1.5 s into a trial of the
// demo replay (source index modulo kReplaySegment in 2048..3072; `trial` 0..3 names one trial,
// -1 any) and the launcher's newest status line is run 1 Running, ACTIVE. So a fault asked for
// then starts after the recovery from the trial's join and, with at most 2.5 s of its own,
// is over before the next join. The source index, or -1 after the timeout.
long waitForPlace(const std::string& log, const std::string& windowsFile, int trial, long timeoutMs, std::string* status) {
    const std::uint64_t start = nowMs();
    for (;;) {
        long source = -1;
        for (const WinLine& w : readWindows(windowsFile))
            if (w.kind == 'W') source = static_cast<long>(w.source);
        std::string newest;
        for (const std::string& one : readLines(log))
            if (one.find("  status run=") != std::string::npos) newest = one;
        if (status != nullptr) *status = newest;
        const long pos = source < 0 ? -1 : source % static_cast<long>(kReplaySegment);
        const bool placed = pos >= 2048 && pos <= 3072 && (trial < 0 || source / static_cast<long>(kReplaySegment) == trial);
        if (placed && newest.find("run=Running runId=1 mode=ACTIVE") != std::string::npos) return source;
        if (nowMs() - start >= static_cast<std::uint64_t>(timeoutMs)) return -1;
        sleepMs(10);
    }
}

// The six fault names of the plan (kill, hang, flood, noise, flatline, rogue), each asked for
// once with faultctl in one run of the real pipeline on the demo replay, in that order:
// kill-classifier in the middle of a grip (hand-close trial, supervisor ACTIVE with target 2),
// then freeze-classifier, flood, noise, flatline, rogue, each after run 1 is ACTIVE again and
// placed by waitForPlace(). What each must show is what its own scenario requires
// (launch-kill-recover, launch-freeze-recover, launch-starve, launch-sensor-faults,
// policy-denied); no limit is new here. Noise is recorded, not judged. The classifier's number
// in a request is read from the launcher's "@status" line.
void launchAllFaults() {
    const std::string name = "launch-all-faults";
    const long kDeadlineMs = static_cast<long>(p::deadlineTicks) * static_cast<long>(p::tickMs);
    const long kFallbackSlackMs = 150;   // launch-starve's
    const long kFaultMs = 2000;          // a sensor fault's 40 hops
    const long kPlaceMs = 16000;         // the first place is 11 s into the file; a later one at most 9 s away
    Launched l;
    startLauncher(l, name, {"-f", replayFile(), "-j", replayJoins(), "-o", gOut + "/" + name, "-s"}, true);
    const std::string& log = l.logFile;
    const std::string base = gOut + "/" + name + ".producer.";
    const std::string win1 = base + "1.windows", win2 = base + "2.windows";
    std::string line, status;
    const auto giveUp = [&](const char* what, const std::string& detail) {
        check(false, what, detail);
        finishLauncher(l, SIGTERM, 3000);
    };
    const auto statusNumber = [](const char* key) { return numberAfter(lastStatusLine(), std::string("\"") + key + "\":"); };
    const auto placeText = [](long source) {
        return "trial " + num(source / static_cast<long>(kReplaySegment)) + ", sample " + num(source % static_cast<long>(kReplaySegment)) +
               " of it (source index " + num(source) + ")";
    };

    const long active1 = waitForLine(log, "mode=ACTIVE", 8000, &line);
    check(active1 > 0 && line.find("run=Running runId=1") != std::string::npos, "the pipeline the launcher started reaches ACTIVE in run 1",
          active1 > 0 ? lineText(line) : "no such line");
    std::string simLine, clfLine;
    waitForLine(log, "spawn hand-sim pid ", 0, &simLine);
    waitForLine(log, "spawn classifier 1 pid ", 0, &clfLine);
    const long sim = numberAfter(simLine, "spawn hand-sim pid ");
    const long clf1 = numberAfter(clfLine, "spawn classifier 1 pid ");
    if (active1 < 0 || sim <= 0 || clf1 <= 0) return giveUp("hand-sim's and classifier 1's pids are in the launcher's log", simLine + "; " + clfLine);

    // 1. kill: the classifier dies in the middle of a grip.
    printf("scenario   -- 1 of 6, kill: waiting for classifier 1's window 1.0 s to 1.5 s into the hand-close trial (10 s into the file)\n");
    const long killAt = waitForPlace(log, win1, 2, kPlaceMs, &status);
    const std::string statusAtKill = lastStatusLine();
    const long number1 = statusNumber("classifier");
    const bool gripSeen = killAt >= 0 && statusAtKill.find("\"runId\":1,\"run\":\"Running\"") != std::string::npos &&
                          statusAtKill.find("\"mode\":\"ACTIVE\"") != std::string::npos && statusAtKill.find("\"target\":2,") != std::string::npos;
    check(gripSeen && number1 == 1,
          "kill: placed inside the hand-close trial with the supervisor ACTIVE in run 1, target 2 (hand close), classifier 1 by the status line",
          killAt < 0 ? "no such place in 16 s; newest status: " + lineText(status) : placeText(killAt) + "; " + statusAtKill);
    if (!gripSeen || number1 != 1) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    const long beforeKill = static_cast<long>(readLines(log).size());
    expectFaultctl({"kill-classifier", "1", num(number1)}, "accepted", 0, "kill: the launcher accepts kill-classifier for run 1, classifier 1");
    std::string killLine, endedLine, leftLine, spawn2Line, auth2Line, backLine;
    const long killed = waitForLine(log, "kill classifier 1 pid " + num(clf1) + ": SIGKILL sent", 1000, &killLine, beforeKill);
    const long ended = waitForLine(log, "classifier 1 pid " + num(clf1) + " ended (signal 9)", 1000, &endedLine, beforeKill);
    check(killed > 0 && ended > 0, "kill: the launcher signals the pid of its own spawn line and reports classifier 1's end",
          ended > 0 ? lineText(endedLine) : "no such line");
    const long left = waitForLine(log, "  status run=", 2000, &leftLine, ended, "mode=ACTIVE");
    check(left > 0 && leftLine.find("run=Running runId=1 mode=HOLD_SAFE") != std::string::npos,
          "kill: the fallback is HOLD_SAFE (the grip is held), run 1 stays Running", left > 0 ? lineText(leftLine) : "never left ACTIVE");
    const long spawn2 = waitForLine(log, "spawn classifier 2 pid ", 2000, &spawn2Line, ended);
    const long clf2 = numberAfter(spawn2Line, "spawn classifier 2 pid ");
    const std::string who2 = "classifier 2 pid " + num(clf2);
    const long auth2 = waitForLine(log, "authorize producer: " + who2 + ": ok", 1000, &auth2Line, spawn2);
    long back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &backLine, auth2);
    check(spawn2 > 0 && auth2 > 0 && clf2 > 0 && clf2 != clf1 && back > 0,
          "kill: recovery: the launcher starts and authorizes classifier 2, and run 1 is ACTIVE again with it",
          back > 0 ? lineText(auth2Line) + "; " + lineText(backLine) : "spawn: " + lineText(spawn2Line));
    if (back < 0 || clf2 <= 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    if (left > 0)
        printf("scenario   info  launch-all-faults kill: kill -> fallback seen %ld ms; kill -> ACTIVE again %ld ms (launcher's stamps, 10 ms loop;"
               " QEMU guest times)\n",
               stampMs(leftLine) - stampMs(killLine), stampMs(backLine) - stampMs(killLine));
    const TypeSeen clfSeen = kernelType(static_cast<pid_t>(clf2));

    // 2. hang: freeze-classifier.
    printf("scenario   -- 2 of 6, hang (freeze-classifier): waiting for the place in the next trial\n");
    long place = waitForPlace(log, win2, -1, kPlaceMs, &status);
    const long number2 = statusNumber("classifier");
    if (place < 0 || number2 != 2) return giveUp("freeze: ACTIVE in run 1 before the request, classifier 2 by the status line", lineText(status));
    long before = static_cast<long>(readLines(log).size());
    expectFaultctl({"freeze-classifier", "1", num(number2)}, "accepted", 0, "freeze: the launcher accepts freeze-classifier for run 1, classifier 2");
    std::string stopLine, contLine;
    const long stopped = waitForLine(log, "freeze " + who2 + ": SIGSTOP sent", 1000, &stopLine, before);
    const long cont = waitForLine(log, "continue " + who2 + ": SIGCONT sent", 2500, &contLine, stopped);
    check(stopped > 0 && cont > 0, "freeze: the launcher stops classifier 2 and itself continues the same pid",
          cont > 0 ? lineText(stopLine) + "; " + lineText(contLine) : "no such lines");
    long leftAt = waitForLine(log, "  status ", 0, &leftLine, stopped, "mode=ACTIVE");
    check(leftAt > stopped && cont > 0 && leftAt < cont && leftLine.find("run=Running runId=1") != std::string::npos,
          "freeze: between stop and continue the supervisor leaves ACTIVE by its deadline, and run 1 goes on",
          leftAt > 0 ? lineText(leftLine) + " at " + placeText(place) : "no status line without ACTIVE after the stop");
    back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &backLine, cont);
    check(back > 0, "freeze: after the continue the supervisor is ACTIVE again in run 1", back > 0 ? lineText(backLine) : "not ACTIVE again in 4 s");
    if (back < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    printf("scenario   info  launch-all-faults freeze: stop -> fallback seen %ld ms; stopped for %ld ms; continue -> ACTIVE again %ld ms"
           " (launcher's stamps; QEMU guest times)\n",
           leftAt > 0 ? stampMs(leftLine) - stampMs(stopLine) : -1, stampMs(contLine) - stampMs(stopLine), stampMs(backLine) - stampMs(contLine));

    // 3. flood: the CPU load on the classifier's CPU.
    printf("scenario   -- 3 of 6, flood: waiting for the place in the next trial\n");
    place = waitForPlace(log, win2, -1, kPlaceMs, &status);
    if (place < 0) return giveUp("flood: ACTIVE in run 1 before the request", lineText(status));
    before = static_cast<long>(readLines(log).size());
    expectFaultctl({"flood", "1"}, "accepted", 0, "flood: the launcher accepts flood for run 1");
    std::string loadLine, loadEnded;
    const long spawned = waitForLine(log, "spawn load pid ", 1000, &loadLine, before);
    const long loadPid = numberAfter(loadLine, "spawn load pid ");
    const long loadGone = waitForLine(log, "load ended: ", 4000, &loadEnded, spawned);
    check(spawned > 0 && loadPid > 0 && loadGone > 0 && loadEnded.find("load ended: exit 0 after ") != std::string::npos,
          "flood: the launcher starts cpu-load and collects it, exit 0", loadGone > 0 ? lineText(loadEnded) : "no `load ended` line in 4 s");
    leftAt = waitForLine(log, "  status ", 0, &leftLine, spawned, "mode=ACTIVE");
    const long fallbackSeen = leftAt > 0 ? stampMs(leftLine) - stampMs(loadLine) : -1;
    check(leftAt > spawned && loadGone > 0 && leftAt < loadGone && leftLine.find("run=Running runId=1") != std::string::npos &&
              fallbackSeen <= kDeadlineMs + kFallbackSlackMs,
          "flood: the supervisor leaves ACTIVE within the deadline plus 150 ms of the load's start, and run 1 goes on",
          leftAt > 0 ? lineText(leftLine) + ", " + num(fallbackSeen) + " ms after the load's spawn line, at " + placeText(place)
                     : "no status line without ACTIVE during the load");
    back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", 4000, &backLine, loadGone);
    check(back > 0, "flood: after the load's end the supervisor is ACTIVE again in run 1", back > 0 ? lineText(backLine) : "not ACTIVE again in 4 s");
    if (back < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    printf("scenario   info  launch-all-faults flood: load start -> fallback seen %ld ms; load end -> ACTIVE again %ld ms (launcher's stamps;"
           " QEMU guest times)\n",
           fallbackSeen, stampMs(backLine) - stampMs(loadEnded));

    // 4. noise: recorded, not judged.
    printf("scenario   -- 4 of 6, noise: waiting for the place in the next trial\n");
    place = waitForPlace(log, win2, -1, kPlaceMs, &status);
    if (place < 0) return giveUp("noise: ACTIVE in run 1 before the request", lineText(status));
    before = static_cast<long>(readLines(log).size());
    expectFaultctl({"noise", "1"}, "accepted", 0, "noise: the launcher accepts noise for run 1");
    std::string noiseSet;
    const long set1 = waitForLine(log, "sensor fault noise: hops ", 1000, &noiseSet, before);
    const long na = numberAfter(noiseSet, "hops "), nb = numberAfter(noiseSet, " to ");
    check(set1 > 0 && na > 0 && nb - na == 39, "noise: the launcher passes it on and logs the 40 hops emg-resmgr named",
          set1 > 0 ? lineText(noiseSet) : "no such line (a refusal would be a `refused` line)");
    sleepMs(kFaultMs + 300);
    {
        std::string seen;
        long changes = 0;
        const std::vector<std::string> lines = readLines(log);
        for (std::size_t i = static_cast<std::size_t>(set1 > 0 ? set1 : before); i < lines.size(); ++i) {
            if (lines[i].find("  status ") == std::string::npos) continue;
            ++changes;
            seen += (seen.empty() ? "" : "; ") + num(stampMs(lines[i]) - stampMs(noiseSet)) + " ms: " + lineText(lines[i]);
        }
        printf("scenario   info  launch-all-faults noise (recorded, not judged): hops %ld to %ld at %s; in the 2300 ms after it was set:"
               " %ld status change(s)%s%s\n",
               na, nb, placeText(place).c_str(), changes, changes == 0 ? ": run 1 Running and ACTIVE throughout" : ": ", seen.c_str());
    }

    // 5. flatline. The place is in a later trial, so the launcher no longer counts the noise as running.
    printf("scenario   -- 5 of 6, flatline: waiting for the place in the next trial (run 1 ACTIVE again after the noise)\n");
    place = waitForPlace(log, win2, -1, kPlaceMs, &status);
    if (place < 0) return giveUp("flatline: after the noise run 1 is Running and ACTIVE before the request", lineText(status));
    before = static_cast<long>(readLines(log).size());
    expectFaultctl({"flatline", "1"}, "accepted", 0, "flatline: the launcher accepts flatline for run 1");
    std::string flatSet;
    const long set2 = waitForLine(log, "sensor fault flatline: hops ", 1000, &flatSet, before);
    const long fa = numberAfter(flatSet, "hops "), fb = numberAfter(flatSet, " to ");
    check(set2 > 0 && fa > nb && fb - fa == 39, "flatline: the launcher passes it on and logs the 40 hops emg-resmgr named",
          set2 > 0 ? lineText(flatSet) : "no such line (a refusal would be a `refused` line)");
    if (set2 < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    leftAt = waitForLine(log, "status ", kFaultMs, &leftLine, set2, "mode=ACTIVE");
    check(leftAt > set2 && leftLine.find("run=Running runId=1") != std::string::npos,
          "flatline: the supervisor leaves ACTIVE by its deadline, and run 1 goes on",
          leftAt > 0 ? lineText(leftLine) + " at " + placeText(place) : "no status line without ACTIVE after the fault was set");
    back = waitForLine(log, "run=Running runId=1 mode=ACTIVE", kFaultMs + 4000, &backLine, leftAt > 0 ? leftAt : set2);
    check(back > 0 && stampMs(backLine) - stampMs(flatSet) >= kFaultMs - 200,
          "flatline: after the fault the supervisor is ACTIVE again in run 1, and not before the flat hops are over",
          back > 0 ? lineText(backLine) + ", " + num(stampMs(backLine) - stampMs(flatSet)) + " ms after the fault was set" : "not ACTIVE again in 6 s");
    if (back < 0) {
        finishLauncher(l, SIGTERM, 3000);
        return;
    }
    if (leftAt > 0)
        printf("scenario   info  launch-all-faults flatline: set -> fallback seen %ld ms; fault end -> ACTIVE again about %ld ms (end taken as"
               " set + 2000 ms; launcher's stamps; QEMU guest times)\n",
               stampMs(leftLine) - stampMs(flatSet), stampMs(backLine) - stampMs(flatSet) - kFaultMs);
    {
        bool ended2 = false;
        for (const std::string& one : readLines(log))
            if (one.find(who2 + " ended") != std::string::npos) ended2 = true;
        const bool third = waitForLine(log, "spawn classifier 3", 0) > 0;
        check(!ended2 && !third && kill(static_cast<pid_t>(clf2), 0) == 0,
              "freeze, flood, noise and flatline were recovered from by the same classifier: no end of classifier 2, no classifier 3, the pid is alive",
              std::string(ended2 ? "classifier 2 ended" : "not ended") + (third ? ", classifier 3 spawned" : ", no classifier 3"));
    }

    // 6. rogue: started by the launcher with the classifier's type and user id.
    printf("scenario   -- 6 of 6, rogue: waiting for the place in the next trial\n");
    place = waitForPlace(log, win2, -1, kPlaceMs, &status);
    if (place < 0) return giveUp("rogue: ACTIVE in run 1 before the request", lineText(status));
    long statusBeforeCount = 0;
    const std::string statusBefore = lastStatusLine(&statusBeforeCount);
    const long refusedBefore = numberAfter(statusBefore, "\"refused\":");
    before = static_cast<long>(readLines(log).size());
    expectFaultctl({"rogue", "1"}, "accepted", 0, "rogue: the launcher accepts rogue for run 1");
    std::string rogueLine, rogueEnded;
    const long rogueSpawn = waitForLine(log, "spawn rogue 1 pid ", 1000, &rogueLine, before);
    const long roguePid = numberAfter(rogueLine, "spawn rogue 1 pid ");
    const long rogueGone = waitForLine(log, "rogue ended: ", 2500, &rogueEnded, rogueSpawn);
    const bool killedRogue = waitForLine(log, "kill rogue ", 0, nullptr, before) > 0;
    check(rogueSpawn > 0 && roguePid > 0 && rogueLine.find(" type sh_classifier_t uid " + num(kClassifierId) + ": " + num(sim) + " " + control::kRogueName) != std::string::npos,
          "rogue: the launcher starts `rogue` as sh_classifier_t, user 2001, with hand-sim's pid of its own spawn line and the fixed name",
          rogueSpawn > 0 ? lineText(rogueLine) : "no spawn line");
    check(rogueGone > 0 && rogueEnded.find("rogue ended: exit 0 after ") != std::string::npos && !killedRogue &&
              numberAfter(rogueEnded, " after ") < static_cast<long>(control::kRogueBoundMs),
          "rogue: bounded and cleaned up: it ends by itself inside the launcher's bound and is collected, exit 0, no kill by the launcher",
          rogueGone > 0 ? lineText(rogueEnded) : "no `rogue ended` line in 2.5 s");
    std::string said;
    for (const std::string& one : readLines(gOut + "/" + name + ".rogue.1")) {
        said += one + "\n";
        printf("scenario   info  rogue: %s\n", one.c_str());
    }
    const std::string selfLine = lineStarting(said, "self pid ");
    check(numberAfter(selfLine, "self pid ") == roguePid && numberAfter(selfLine, " uid ") == kClassifierId &&
              numberAfter(selfLine, " euid ") == kClassifierId && numberAfter(selfLine, " egid ") == kClassifierId && clfSeen.ok &&
              clfSeen.typeId != 0 && numberAfter(selfLine, " type ") == static_cast<long>(clfSeen.typeId),
          "rogue: its own first line names the pid of the launcher's spawn line, user and group 2001 and classifier 2's type id (the kernel's)",
          (selfLine.empty() ? std::string("no such line") : selfLine) + "; classifier 2: " + kernelTypeText(static_cast<pid_t>(clf2)));
    const std::string openLine = lineStarting(said, "open /dev/emg ");
    const std::string readLine = lineStarting(said, "read /dev/emg ");
    check(openLine == "open /dev/emg -> 0" && numberAfter(readLine, "read /dev/emg -> ") > 64 && numberAfter(readLine, " hop ") > 0 &&
              endsWith(readLine, "magic ok"),
          "rogue: control, permitted by the policy: it opens /dev/emg and reads one hop", openLine + "; " + (readLine.empty() ? "no read line" : readLine));
    const std::string rKill = lineStarting(said, "kill SIGTERM pid ");
    check(rKill == "kill SIGTERM pid " + num(sim) + " -> -1 Operation not permitted",
          "rogue: refused by the kernel, because of user id 2001: SIGTERM to hand-sim", rKill.empty() ? "no such line" : rKill);
    const std::string rAttach = lineStarting(said, "name_attach ");
    check(rAttach == std::string("name_attach ") + control::kRogueName + " -> -1 Permission denied",
          "rogue: refused by the kernel, because of the type (no attach rule): name_attach of a new name", rAttach.empty() ? "no such line" : rAttach);
    const std::string rConnect = lineStarting(said, "name_open ");
    check(rConnect == std::string("name_open ") + control::kLauncherName + " -> -1 Operation not permitted",
          "rogue: refused by the kernel, because of the type (no connect rule): the connect to the launcher's control name",
          rConnect.empty() ? "no such line" : rConnect);
    const std::string rRewind = lineStarting(said, "rewind /dev/emg ");
    sleepMs(100);   // emg-resmgr's line comes through the launcher's pipe
    {
        const std::string capturedNow = capturedSoFar();
        const long refusals = countText(capturedNow, "emg-resmgr: rewind refused");
        const std::string refusedText = "emg-resmgr: rewind refused: pid " + num(roguePid) + " type " + num(static_cast<long>(clfSeen.typeId)) + "\n";
        check(rRewind == "rewind /dev/emg -> -1 Operation not permitted" && refusals == 1 && countText(capturedNow, refusedText) == 1,
              "rogue: refused by emg-resmgr itself, NOT by the kernel: the rewind of /dev/emg; emg-resmgr's one line in the whole run names `rogue`'s pid",
              (rRewind.empty() ? std::string("no such line") : rRewind) + "; " + num(refusals) + " `rewind refused` line(s) of emg-resmgr");
    }
    check(countText(said, "\n") == 7 && countText(said, "posix_spawn") == 0,
          "rogue: the launcher's form makes attempts 1 to 5 only: seven lines, no posix_spawn", num(countText(said, "\n")) + " line(s)");
    {
        // Two more status lines of the launcher, so that the newest was asked for after `rogue` ended.
        const std::uint64_t waitStart = nowMs();
        long statusCount = 0;
        std::string statusAfter;
        do {
            sleepMs(20);
            statusAfter = lastStatusLine(&statusCount);
        } while (statusCount < statusBeforeCount + 2 && nowMs() - waitStart < 2000);
        sleepMs(500);
        statusAfter = lastStatusLine(&statusCount);
        const long refusedAfter = numberAfter(statusAfter, "\"refused\":");
        const bool fresh = statusCount >= statusBeforeCount + 2;
        long statusLines = 0;
        const std::vector<std::string> all = readLines(log);
        for (std::size_t i = static_cast<std::size_t>(before); i < all.size(); ++i)
            if (all[i].compare(0, 8, "launcher") == 0 && all[i].find("  status ") != std::string::npos) ++statusLines;
        check(fresh && statusLines == 0 && statusAfter.find("\"runId\":1,\"run\":\"Running\"") != std::string::npos &&
                  statusAfter.find("\"mode\":\"ACTIVE\"") != std::string::npos,
              "rogue: the mode is unchanged: ACTIVE in run 1 by status lines newer than `rogue`'s end, and no change of run or mode since the request",
              fresh ? num(statusLines) + " status change(s) since the request, at " + placeText(place) + "; " + statusAfter : "no newer @status line in 2 s");
        check(fresh && refusedBefore >= 0 && refusedAfter == refusedBefore,
              "rogue: the supervisor's refused count did not move: none of the refusals is the supervisor's",
              num(refusedBefore) + " before, " + num(refusedAfter) + " after");
    }
    {
        bool simEnded = false;
        for (const std::string& one : readLines(log))
            if (one.find("hand-sim pid " + num(sim) + " ended") != std::string::npos) simEnded = true;
        check(!simEnded && kill(static_cast<pid_t>(sim), 0) == 0, "after all six: hand-sim is alive, the launcher never reported its end",
              simEnded ? "hand-sim ended" : "alive");
    }

    printf("scenario   -- SIGTERM to the launcher: stop request\n");
    const std::uint64_t stopAt = nowMs();
    const int rc = finishLauncher(l, SIGTERM, 2000);
    check(rc == 0, "the launcher exits 0 within 2 s", "exit " + num(rc) + " after " + num(static_cast<long>(nowMs() - stopAt)) + " ms");
    for (int i = 0; i < 400 && emgPathExists(); ++i) sleepMs(5);
    check(!emgPathExists(), "/dev/emg is gone", emgPathExists() ? "still there" : "gone");

    // The whole log, now complete.
    const char* const kOrder[] = {"request: kill-classifier run 1 classifier 1 ", "request: freeze-classifier run 1 classifier 2 ",
                                  "request: flood run 1 ", "request: noise run 1 ", "request: flatline run 1 ", "request: rogue run 1 "};
    long requests = 0, inOrder = 0, spawns = 0, others = 0, left0 = 0;
    std::string pidsLeft;
    for (const std::string& one : readLines(log)) {
        if (one.compare(0, 8, "launcher") != 0) continue;
        if (one.find("  request: ") != std::string::npos && one.find("request: stop") == std::string::npos) {
            if (requests < 6 && one.find(kOrder[requests]) != std::string::npos && endsWith(one, ": accepted")) ++inOrder;
            ++requests;
        }
        if (one.find("  spawn ") != std::string::npos) {
            ++spawns;
            const long pid = numberAfter(one, " pid ");
            if (pid > 0 && !(kill(static_cast<pid_t>(pid), 0) == -1 && errno == ESRCH)) {
                ++left0;
                pidsLeft += " " + num(pid);
            }
        }
        if (one.find("restart sent") != std::string::npos || one.find("runId=2") != std::string::npos || one.find("run=Failed") != std::string::npos ||
            one.find("FAILED") != std::string::npos || one.find("NOT collected") != std::string::npos)
            ++others;
    }
    check(requests == 6 && inOrder == 6,
          "whole log: six request lines and no other, each accepted, in the order kill-classifier, freeze-classifier, flood, noise, flatline, rogue",
          num(requests) + " request line(s), " + num(inOrder) + " as expected");
    check(spawns == 7 && others == 0 && left0 == 0,
          "whole log: seven spawns (the four, classifier 2, the load, the rogue), none of their pids is left; run 1 never Failed, no run 2, no restart",
          num(spawns) + " spawn line(s), " + num(others) + " line(s) of a failure, a restart or run 2; pids left:" + (pidsLeft.empty() ? " none" : pidsLeft));

    // The step log: one run, and the grip at the kill.
    const std::vector<StepLine> steps = readSteps(gOut + "/" + name);
    std::size_t replaced = steps.size();
    long runs = 0, replacements = 0;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (steps[i].kind == -1) ++runs;
        if (steps[i].kind == 4) {
            ++replacements;
            replaced = i;   // the last one: classifier 2 becomes the producer
        }
    }
    StepLine lastCommand;   // classifier 1's last command the supervisor took
    for (std::size_t i = 0; i < replaced && i < steps.size(); ++i)
        if (steps[i].kind == 1) lastCommand = steps[i];
    check(runs == 1 && replacements == 2 && lastCommand.kind == 1 && lastCommand.mode == kActive && lastCommand.target == 2 &&
              lastCommand.lastForce > static_cast<long>(p::holdThreshold),
          "step log: one run, two session replacements; at classifier 1's last command the supervisor was ACTIVE with target 2 and a force above holdThreshold: the kill came mid-grip",
          num(runs) + " run(s), " + num(replacements) + " replacement(s); last command of classifier 1: seq " + num(lastCommand.a) + ", gesture " +
              num(lastCommand.b) + ", mode " + num(lastCommand.mode) + ", target " + num(lastCommand.target) + ", force " +
              num(lastCommand.lastForce) + " (holdThreshold " + num(static_cast<long>(p::holdThreshold)) + ")");
}

void killReader(pid_t pid, const std::string& file) {
    stopChild(pid);
    if (FILE* f = fopen(file.c_str(), "a")) {  // so the checker knows why there is no info line
        fputs("K\n", f);
        fclose(f);
    }
}

// emg-resmgr with -R, as the launcher starts it, against a supervisor that gives it no receipt:
// absent, refusing, without a run, silent, ended. In every phase the readers that are not held
// get consecutive hops with no overrun, one per 50 ms, with receipt id 0.
//
// As built, and shown here, not changed: no time limit is set on a registration. While the
// supervisor is silent (phase 4: SIGSTOP for 600 ms) the worker and every reader whose hop
// completes a window are held for as long as the supervisor is silent: eight reads fill the
// worker's list (kPendingMax), the ninth reader goes on with id 0. A place freed by a reader
// that ends is taken by the next read whose hop completes a window, so the reader that went on
// may be held too from then on (printed, not required). After a failed send emg-resmgr does not
// open the supervisor's name again (phase 6): in the launcher's pipeline the supervisor's end
// ends the pipeline.
//
// Not shown: which of the eight held reads the worker was sending for; an unblock without a
// close (the reader fixture ends when it is killed); msg::Registered results 2 to 6 through
// emg-resmgr (the scenario `receipts` shows them with the producer fixture).
void sourceFailures() {
    const std::string name = "source-failures";
    const long kHopMs = 50;
    gScenario = name;
    pthread_mutex_lock(&gCapturedLock);
    gCaptured.clear();
    pthread_mutex_unlock(&gCapturedLock);
    if (pipe(gCaptureFds) != 0) {
        fprintf(stderr, "scenario: pipe: %s\n", strerror(errno));
        exit(2);
    }
    static int captureFd;
    captureFd = gCaptureFds[0];
    pthread_t capture;
    pthread_create(&capture, nullptr, captureOutput, &captureFd);
    const std::string record = gOut + "/" + name + ".source.1.sent";

    // ---- 1: no supervisor ----
    printf("scenario   -- 1: emg-resmgr -R with no supervisor; reader 1 reads for 500 ms\n");
    const pid_t resmgr = startResmgr(name, {"-R", "-r", record});
    std::vector<pid_t> readers(9, -1);
    std::vector<std::string> files(9);
    readers[0] = startReader({"-i"}, &files[0]);
    sleepMs(500 + kHopMs);   // the first hop after an open is up to one hop away
    std::size_t at = readIds(files[0]).size();
    HopSpan sp = hopSpan(files[0], 0, at);
    SourceRecord src = readSource(record);
    check(servedWithoutReceipts(sp, 500), "1: reader 1 gets one hop per 50 ms, consecutive, no overrun, every receipt id 0", sp.text);
    check(src.g == 0 && src.h.empty() && countText(capturedSoFar(), "emg-resmgr: no supervisor name") == 1,
          "1: emg-resmgr says `no supervisor name` once, and its record has no registration",
          num(src.g) + " G line(s), " + num(static_cast<long>(src.h.size())) + " H line(s), " +
              num(countText(capturedSoFar(), "emg-resmgr: no supervisor name")) + " such line(s)");

    // ---- 2: a supervisor that has not been told who the source is ----
    printf("scenario   -- 2: a supervisor that requires receipts; emg-resmgr is not named as the source; 300 ms\n");
    const pid_t sup = startSupervisor(name, {}, true);
    std::size_t from = readIds(files[0]).size();
    std::size_t hFrom = src.h.size();
    sleepMs(300);
    const long refusedBefore = resultCount(readSource(record), hFrom, "refused");
    msg::StatusReply s = status();
    src = readSource(record);
    at = readIds(files[0]).size();
    sp = hopSpan(files[0], from, at);
    const long refused = resultCount(src, hFrom, "refused");
    check(s.receipts == 1 && refused >= 3 && refused == static_cast<long>(src.h.size() - hFrom) && refusedBefore <= static_cast<long>(s.unauthorized) &&
              static_cast<long>(s.unauthorized) <= refused + 1,
          "2: every registration is refused (`H <n> refused 0`), and the supervisor counted them as refused messages",
          resultCounts(src, hFrom) + "; StatusReply.unauthorized " + num(s.unauthorized) + ", receipts " + num(s.receipts));
    check(servedWithoutReceipts(sp, 300), "2: reader 1 goes on: one hop per 50 ms, consecutive, no overrun, every receipt id 0", sp.text);

    // ---- 3: named as the source, no run ----
    printf("scenario   -- 3: emg-resmgr named as the source; no run; 300 ms\n");
    authorize(msg::Role::Source, resmgr);
    sleepMs(kHopMs + 10);   // a registration that was on its way at the authorization
    from = readIds(files[0]).size();
    hFrom = readSource(record).h.size();
    sleepMs(300);
    s = status();
    src = readSource(record);
    at = readIds(files[0]).size();
    sp = hopSpan(files[0], from, at);
    const long noRun = resultCount(src, hFrom, "1");
    check(s.run == msg::Run::WaitingForForce && s.runId == 0 && noRun >= 3 && noRun == static_cast<long>(src.h.size() - hFrom) &&
              src.h.back().id == 0,
          "3: without a run every registration is answered NoRun (`H <n> 1 0`)",
          resultCounts(src, hFrom) + "; run " + kRunNames[static_cast<int>(s.run)]);
    check(servedWithoutReceipts(sp, 300), "3: reader 1 goes on: one hop per 50 ms, consecutive, no overrun, every receipt id 0", sp.text);

    // ---- 4: a supervisor that does not answer ----
    printf("scenario   -- 4: eight more readers; then SIGSTOP to the supervisor for 600 ms (no run; no status request meanwhile)\n");
    for (std::size_t i = 1; i < 9; ++i) readers[i] = startReader({"-i"}, &files[i]);
    sleepMs(400);   // every open has four hops in a row and more
    // The stop is placed 5 to 11 hops after a segment start of the synthetic file (25 hops a
    // segment): the next hop of every reader completes a window, and no join falls into the stop.
    for (int i = 0; i < 300; ++i) {
        const auto ids = readIds(files[0]);
        if (!ids.empty() && (ids.back().first - 1) % 25 >= 5 && (ids.back().first - 1) % 25 <= 11) break;
        sleepMs(5);
    }
    std::vector<std::size_t> c0(9), c1(9), c2(9), c3(9);
    for (std::size_t i = 0; i < 9; ++i) c0[i] = readIds(files[i]).size();
    hFrom = readSource(record).h.size();
    kill(sup, SIGSTOP);
    const std::uint64_t stopAt = nowMs();
    sleepMs(250);   // five hops: all eight are held by now
    for (std::size_t i = 0; i < 9; ++i) c1[i] = readIds(files[i]).size();
    const std::uint64_t watchFrom = nowMs();
    sleepMs(200);
    for (std::size_t i = 0; i < 9; ++i) c2[i] = readIds(files[i]).size();
    const long watched = static_cast<long>(nowMs() - watchFrom);
    std::vector<std::size_t> held;
    long wentOn = -1, others = 0;
    std::string counts;
    for (std::size_t i = 0; i < 9; ++i) {
        const long got = static_cast<long>(c2[i] - c1[i]);
        counts += (counts.empty() ? "" : " ") + num(got);
        if (got == 0) held.push_back(i);
        else if (got >= watched / kHopMs - 1 && got <= watched / kHopMs + 1 && wentOn == -1) wentOn = static_cast<long>(i);
        else ++others;
    }
    check(c0[8] >= 4 && held.size() == 8 && wentOn != -1 && others == 0,
          "4: with the supervisor stopped, eight readers get no hop (the worker's list of 8 is full) and exactly one goes on",
          "hops per reader 1..9 in " + num(watched) + " ms, from 250 ms after the stop: " + counts);
    if (wentOn != -1) {
        sp = hopSpan(files[static_cast<std::size_t>(wentOn)], c0[static_cast<std::size_t>(wentOn)], c2[static_cast<std::size_t>(wentOn)]);
        check(sp.readable && sp.gaps == 0 && !sp.overrun && sp.nonzero == 0 && sp.meanUs > 49000 && sp.meanUs < 51000,
              "4: the reader that goes on gets one hop per 50 ms, consecutive, no overrun, every receipt id 0",
              "reader " + num(wentOn + 1) + ": " + sp.text);
    }
    // Two held readers end; never reader 1, which the later phases use.
    std::vector<std::size_t> killed;
    for (std::size_t i : held)
        if (i != 0 && killed.size() < 2) killed.push_back(i);
    for (std::size_t i : killed) {
        killReader(readers[i], files[i]);
        readers[i] = -1;
    }
    sleepMs(30);
    const std::string saidAtKill = capturedSoFar();
    const long unblocked = countText(saidAtKill, "emg-resmgr: a read that waited for its window's registration was unblocked");
    const long dropped = countText(saidAtKill, "emg-resmgr: an open closed with a read waiting for its window's registration; dropped");
    check(killed.size() == 2 && unblocked + dropped >= 2 && waitpid(resmgr, nullptr, WNOHANG) == 0 && emgPathExists(),
          "4: SIGKILL to two held readers: emg-resmgr answers their reads (unblocked or dropped) and stays up",
          num(static_cast<long>(killed.size())) + " killed, " + num(unblocked) + " `unblocked` line(s), " + num(dropped) + " `dropped` line(s), path " +
              (emgPathExists() ? "present" : "gone"));
    sleepUntil(stopAt + 600);
    for (std::size_t i = 0; i < 9; ++i) c3[i] = readIds(files[i]).size();
    const long stoppedFor = static_cast<long>(nowMs() - stopAt);
    kill(sup, SIGCONT);
    if (wentOn != -1)
        printf("scenario   info  source-failures: after the two kills the reader that went on (reader %ld) read %ld more hop(s) until the"
               " continue, %ld ms after the stop: a freed place is taken by the next read whose hop completes a window (not required)\n",
               wentOn + 1, static_cast<long>(c3[static_cast<std::size_t>(wentOn)] - c2[static_cast<std::size_t>(wentOn)]), stoppedFor);
    sleepMs(600);
    long resumed = 0, heldLeft = 0;
    std::string resumedText;
    for (std::size_t i : held) {
        if (readers[i] == -1) continue;
        ++heldLeft;
        const Hops h = readHops(files[i]);
        const std::size_t k = c1[i];   // the hop that waited at the worker, then the first one after it
        bool ok = k >= 1 && h.hops.size() >= k + 8 && h.hops[k].hop == h.hops[k - 1].hop + 1 && h.hops[k].overruns == h.hops[k - 1].overruns;
        long lost = -1;
        if (ok) {
            lost = static_cast<long>(h.hops[k + 1].overruns - h.hops[k].overruns);
            ok = lost >= 1 && h.hops[k + 1].hop == h.hops[k].hop + 1 + static_cast<unsigned long long>(lost);
            for (std::size_t j = k + 2; ok && j < h.hops.size(); ++j)
                ok = h.hops[j].hop == h.hops[j - 1].hop + 1 && h.hops[j].overruns == h.hops[k + 1].overruns;
        }
        if (ok) ++resumed;
        resumedText += (resumedText.empty() ? "" : "; ") + ("reader " + num(static_cast<long>(i) + 1) + ": lost " + num(lost) + ", " +
                                                           num(static_cast<long>(h.hops.size() - k)) + " hop(s) since");
    }
    check(heldLeft == 6 && resumed == 6,
          "4: after the continue the six held readers read again: the hop that waited, then a hop with the count of the hops lost meanwhile, then consecutive hops",
          resumedText);
    src = readSource(record);
    s = status();
    check(src.g - static_cast<long>(src.h.size()) >= 0 && src.g - static_cast<long>(src.h.size()) <= 1 && waitpid(resmgr, nullptr, WNOHANG) == 0 &&
              s.run == msg::Run::WaitingForForce,
          "4: emg-resmgr's record has an answer for every registration it sent (at most one on its way), and it runs on; still no run",
          num(src.g) + " G line(s), " + num(static_cast<long>(src.h.size())) + " H line(s); since the stop: " + resultCounts(src, hFrom));
    printf("scenario   info  source-failures: the supervisor was stopped for %ld ms (the scenario's count; QEMU guest times)\n", stoppedFor);

    // ---- 5: the control: a run, and reader 1 as the producer ----
    printf("scenario   -- 5: the other readers end; force fixture, run 1, reader 1 named as the producer; 600 ms\n");
    for (std::size_t i = 1; i < 9; ++i) {
        if (readers[i] == -1) continue;
        killReader(readers[i], files[i]);
        readers[i] = -1;
    }
    startFixture();
    expectRun("5: run starts on the first fresh force reading", msg::Run::Running, 500);
    authorize(msg::Role::Producer, readers[0]);
    sleepMs(kHopMs + 10);
    from = readIds(files[0]).size();
    hFrom = readSource(record).h.size();
    sleepMs(600);
    at = readIds(files[0]).size();
    src = readSource(record);
    sp = hopSpan(files[0], from, at);
    long known = 0;
    {
        const auto ids = readIds(files[0]);
        for (std::size_t i = from; i < at && i < ids.size(); ++i) {
            if (ids[i].second == 0) continue;
            for (std::size_t j = 0; j < src.h.size(); ++j)   // the whole record: an id is given once
                if (src.h[j].result == "0" && src.h[j].id == ids[i].second) {
                    ++known;
                    break;
                }
        }
    }
    check(sp.readable && sp.gaps == 0 && !sp.overrun && sp.nonzero >= 5 && sp.rising && known == sp.nonzero,
          "5: registration works again: reader 1's hops carry rising nonzero receipt ids, each one stored (`H <n> 0 <id>`) in emg-resmgr's record",
          sp.text + "; " + num(known) + " of them in the record; " + resultCounts(src, hFrom));

    // ---- 6: the supervisor ends ----
    printf("scenario   -- 6: the supervisor is ended; emg-resmgr and reader 1 run on for 500 ms\n");
    for (pid_t& c : gChildren)
        if (c == resmgr || c == readers[0]) c = -1;   // finish() stops every other child
    finish(sup);
    gChildren.push_back(resmgr);
    gChildren.push_back(readers[0]);
    sleepMs(kHopMs + 10);
    from = readIds(files[0]).size();
    hFrom = readSource(record).h.size();
    sleepMs(500);
    at = readIds(files[0]).size();
    src = readSource(record);
    sp = hopSpan(files[0], from, at);
    const long failed = resultCount(src, hFrom, "failed");
    check(failed >= 3 && failed == static_cast<long>(src.h.size() - hFrom) && waitpid(resmgr, nullptr, WNOHANG) == 0,
          "6: every registration fails (`H <n> failed 0`); emg-resmgr runs on", resultCounts(src, hFrom));
    check(servedWithoutReceipts(sp, 500), "6: reader 1 goes on: one hop per 50 ms, consecutive, no overrun, every receipt id 0", sp.text);
    const HopSpan whole = hopSpan(files[0], 0, at);
    printf("scenario   info  source-failures: reader 1 over all six phases: %s\n", whole.text.c_str());

    killReader(readers[0], files[0]);
    finishEmg();
    close(gCaptureFds[1]);
    gCaptureFds[1] = -1;
    pthread_join(capture, nullptr);
    gCaptureFds[0] = -1;
    const std::string said = capturedSoFar();
    const long refusedLines = countText(said, "REFUSED window registration from pid " + num(resmgr) + ": not the authorized sender");
    const long refusedInAll = resultCount(readSource(record), 0, "refused");
    check(refusedLines == refusedInAll && refusedInAll >= refused,
          "2: the supervisor printed one `REFUSED window registration` line per refused registration of the whole record",
          num(refusedLines) + " line(s), " + num(refusedInAll) + " refused in the record");
    check(countText(said, "emg-resmgr: window registration refused") == 1 && countText(said, "emg-resmgr: window registration failed") == 1 &&
              countText(said, "emg-resmgr: no supervisor name") == 1,
          "emg-resmgr printed one line for each kind of failure: no supervisor name, refused, failed",
          num(countText(said, "emg-resmgr: no supervisor name")) + ", " + num(countText(said, "emg-resmgr: window registration refused")) + ", " +
              num(countText(said, "emg-resmgr: window registration failed")));
}

// Scenarios that measure and are run one at a time by name (`make starve-emg`); `all` and
// `list` do not include them.
const struct {
    const char* name;
    void (*run)();
} kMeasurements[] = {
    {"starve-emg-a", [] { starveEmg('A'); }},
    {"starve-emg-b", [] { starveEmg('B'); }},
    {"starve-emg-c", [] { starveEmg('C'); }},
    {"starve-emg-trace", [] { starveEmg('B', true); }},
};

struct Entry {
    const char* name;
    void (*run)();
};

const Entry kScenarios[] = {
    {"no-initial-force", noInitialForce},
    {"kill-empty", killEmpty},
    {"hang-holding", hangHolding},
    {"kill-holding", [] { lossOther(true); }},
    {"hang-empty", [] { lossOther(false); }},
    {"deadline-boundary", deadlineBoundary},
    {"hold-timeout", holdTimeout},
    {"force-loss-gripping", [] { forceLoss(true); }},
    {"force-loss-empty", [] { forceLoss(false); }},
    {"restart-gripping", restartGripping},
    {"force-future-timestamp",
     [] { badForce("force-future-timestamp", "-f", msg::FailReason::ForceTimestamp, "future timestamp latches FAILED"); }},
    {"force-repeated-sample",
     [] { badForce("force-repeated-sample", "-b", msg::FailReason::ForceOrder, "repeated sample number latches FAILED"); }},
    {"unauthorized", unauthorized},
    {"log-full", logFull},
    {"events-slow-reader", eventsSlowReader},
    {"events-overflow", eventsOverflow},
    {"events-old-run", eventsOldRun},
    {"events-flood", eventsFlood},
    {"trace-order", traceOrder},
    {"trace-order-fail", traceOrderFail},
    {"sim-grip", simGrip},
    {"sim-force-loss-gripping", [] { simForceLoss(true); }},
    {"sim-force-loss-empty", [] { simForceLoss(false); }},
    {"sim-consumer-loss", simConsumerLoss},
    {"sim-restart-gripping", simRestartGripping},
    {"sim-telemetry", simTelemetry},
    {"sim-telemetry-stalled", simTelemetryStalled},
    {"emg-live-head", emgLiveHead},
    {"emg-overrun", emgOverrun},
    {"emg-reopen", emgReopen},
    {"emg-rewind-joins", emgRewindJoins},
    {"clf-replay", clfReplay},
    {"clf-overrun", clfOverrun},
    {"clf-restart", clfRestart},
    {"clf-flatline", clfFlatline},
    {"launch-kill-recover", launchKillRecover},
    {"launch-orphan-cleanup", launchOrphanCleanup},
    {"launch-freeze-recover", launchFreezeRecover},
    {"launch-sensor-faults", launchSensorFaults},
    {"launch-sched", launchSched},
    {"launch-types", launchTypes},
    {"policy-denied", policyDenied},
    {"launch-all-faults", launchAllFaults},
    {"emg-fault", emgFault},
    {"load-alone", loadAlone},
    {"launch-starve", launchStarve},
    {"launch-wrist-respawn", launchWristRespawn},
    {"receipts", receipts},
    {"source-failures", sourceFailures},
};

}  // namespace

int main(int argc, char** argv) {
    for (int opt; (opt = getopt(argc, argv, "b:o:")) != -1;) {
        if (opt == 'b') gBin = optarg;
        else if (opt == 'o') gOut = optarg;
        else return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string want = optind < argc ? argv[optind] : "list";
    if (want == "list") {
        for (const Entry& e : kScenarios) printf("%s\n", e.name);
        return 0;
    }
    int ran = 0;
    for (const Entry& e : kScenarios) {
        if (want != "all" && want != e.name) continue;
        printf("scenario === %s ===\n", e.name);
        const int before = gFailures;
        e.run();
        printf("scenario === %s: %s ===\n\n", e.name, gFailures == before ? "PASS" : "FAIL");
        ++ran;
    }
    for (const auto& m : kMeasurements) {
        if (want != m.name) continue;
        printf("scenario === %s ===\n", m.name);
        const int before = gFailures;
        m.run();
        printf("scenario === %s: %s ===\n\n", m.name, gFailures == before ? "PASS" : "FAIL");
        ++ran;
    }
    if (ran == 0) {
        fprintf(stderr, "scenario: unknown scenario %s\n", want.c_str());
        return 2;
    }
    printf("scenario summary: %d scenario(s), %d failed check(s)\n", ran, gFailures);
    return gFailures == 0 ? 0 : 1;
}
