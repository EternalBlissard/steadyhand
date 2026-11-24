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
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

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
