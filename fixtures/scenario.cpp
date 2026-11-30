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
// The emg-* scenarios run emg-resmgr alone, without a supervisor: each reader's record goes to
// <out-dir>/<name>.reader.<n>.hops (tests/check_emg_hops.py).
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <pthread.h>
#include <spawn.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/messages.h"
#include "../common/params.h"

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
    const int rc = posix_spawn(&pid, path.c_str(), nullptr, nullptr, argv.data(), environ);
    if (rc != 0) {
        fprintf(stderr, "scenario: cannot start %s: %s\n", path.c_str(), strerror(rc));
        exit(2);
    }
    gChildren.push_back(pid);
    return pid;
}

void stopChild(pid_t pid) {
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    for (pid_t& c : gChildren)
        if (c == pid) c = -1;
}

template <typename M>
bool request(const M& m, void* reply = nullptr, std::size_t size = 0) {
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
    return gOut + "/" + gScenario + "." + role + "." + num(++count) + ".sent";
}

pid_t startSupervisor(const std::string& name, const std::vector<std::string>& extra = {}) {
    gScenario = name;
    gProducers = gFixtures = 0;
    std::vector<std::string> args = {"supervisor", "-o", gOut + "/" + name};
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
    s = status();  // same thread as the restart: no force sample can have been handled between
    check(s.run == msg::Run::WaitingForForce && s.pendingRunId == 2 && s.forceWaiting == 0,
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
    s = status();  // same thread as the restart: no force sample can have been handled between
    check(s.run == msg::Run::WaitingForForce && s.pendingRunId == 2 && s.forceWaiting == 0,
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
    s = status();  // same thread as the restart: no force sample can have been handled between
    check(s.run == msg::Run::WaitingForForce && s.pendingRunId == 2 && s.forceWaiting == 0,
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

pid_t startResmgr(const std::string& name, const std::vector<std::string>& extra = {}) {
    gScenario = name;
    gReaders = 0;
    writeSyntheticEmg();
    std::vector<std::string> args = {"emg-resmgr", "-f", emgFile(), "-j", joinsFile()};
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
    {"sim-grip", simGrip},
    {"sim-force-loss-gripping", [] { simForceLoss(true); }},
    {"sim-force-loss-empty", [] { simForceLoss(false); }},
    {"sim-consumer-loss", simConsumerLoss},
    {"sim-restart-gripping", simRestartGripping},
    {"emg-live-head", emgLiveHead},
    {"emg-overrun", emgOverrun},
    {"emg-reopen", emgReopen},
    {"emg-rewind-joins", emgRewindJoins},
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
    if (ran == 0) {
        fprintf(stderr, "scenario: unknown scenario %s\n", want.c_str());
        return 2;
    }
    printf("scenario summary: %d scenario(s), %d failed check(s)\n", ran, gFailures);
    return gFailures == 0 ? 0 : 1;
}
