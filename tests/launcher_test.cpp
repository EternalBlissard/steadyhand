// Host tests for the launcher's policy (launcher/lifecycle.cpp): start order, start
// timeouts, which child is started again and when, restart and stop requests, and the
// argument lists of an audit run and a demo run.
//
//   launcher_test
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdio>
#include <string>
#include <vector>

#include "../launcher/lifecycle.h"

using namespace steadyhand::launch;

namespace {

int checks = 0;
int failures = 0;

void expect(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAIL %s\n", what.c_str());
    }
}

// Actions as one string, so a whole reaction is compared at once. Say lines are left out:
// they are log text only.
std::string show(const std::vector<Action>& actions) {
    std::string s;
    for (const Action& a : actions) {
        std::string one;
        switch (a.kind) {
            case ActionKind::Spawn:
                one = std::string("spawn ") + program(a.role);
                if (a.role == Role::Classifier) one += " " + std::to_string(a.number);
                break;
            case ActionKind::Authorize: one = std::string("authorize ") + program(a.role); break;
            case ActionKind::Wait:
                one = a.await == Await::SupervisorName ? "wait name"
                      : a.await == Await::RunRunning   ? "wait running"
                      : a.await == Await::EmgPath      ? "wait emg"
                                                       : "wait none";
                break;
            case ActionKind::SendRestart: one = "restart"; break;
            case ActionKind::Stop: one = std::string("stop ") + program(a.role); break;
            case ActionKind::SendQuit: one = "quit"; break;
            case ActionKind::ExitWithSupervisor: one = "exit with supervisor"; break;
            case ActionKind::Exit: one = "exit " + std::to_string(a.exitCode); break;
            case ActionKind::Say: continue;
        }
        s += (s.empty() ? "" : "; ") + one;
    }
    return s;
}

std::string join(const std::vector<std::string>& args) {
    std::string s;
    for (const std::string& a : args) s += (s.empty() ? "" : " ") + a;
    return s;
}

Event at(EventKind kind, std::uint64_t nowMs, Role role = Role::Supervisor) {
    Event e;
    e.kind = kind;
    e.nowMs = nowMs;
    e.role = role;
    return e;
}

Config audit() {
    Config c;
    c.emgFile = "replay.emg";
    c.joins = "replay.joins";
    c.prefix = "logs/run";
    return c;
}

const char* const kStopAllExit1 = "stop classifier; stop emg-resmgr; stop hand-sim; stop supervisor; exit 1";
const char* const kCleanStop = "stop classifier; stop emg-resmgr; stop hand-sim; quit; exit with supervisor";

// Everything every test's reactions said, to prove that no restart is sent unasked.
std::string gAll;
bool gRestartAllowed = false;

std::string react(Lifecycle& lc, const Config& c, const Event& e) {
    const std::string s = show(handle(lc, c, e));
    if (!gRestartAllowed) expect(s.find("restart") == std::string::npos, "no restart without a request: " + s);
    gAll += s + "\n";
    return s;
}

// The pipeline up with classifier 1, at time 100.
Lifecycle up(const Config& c) {
    Lifecycle lc;
    react(lc, c, at(EventKind::Begin, 0));
    react(lc, c, at(EventKind::StepDone, 30));
    react(lc, c, at(EventKind::StepDone, 60));
    react(lc, c, at(EventKind::StepDone, 100));
    return lc;
}

void startOrder() {
    const Config c = audit();
    Lifecycle lc;
    expect(react(lc, c, at(EventKind::Begin, 0)) == "spawn supervisor; wait name", "first the supervisor, then its name");
    expect(react(lc, c, at(EventKind::Tick, 10)).empty(), "nothing more while the name is awaited");
    expect(react(lc, c, at(EventKind::StepDone, 30)) == "spawn hand-sim; authorize hand-sim; wait running",
           "hand-sim is authorized right after its spawn, then the run is awaited");
    expect(react(lc, c, at(EventKind::StepDone, 60)) == "spawn emg-resmgr; wait emg", "then emg-resmgr and /dev/emg");
    expect(react(lc, c, at(EventKind::StepDone, 100)) == "spawn classifier 1; authorize classifier",
           "classifier 1 is authorized right after its spawn");
    expect(lc.phase == Phase::Up && lc.classifiers == 1, "the start is complete");
    expect(react(lc, c, at(EventKind::StepDone, 110)).empty(), "a further step-done changes nothing");
    expect(react(lc, c, at(EventKind::Tick, 100000)).empty(), "no timeout once the start is complete");
    expect(react(lc, c, at(EventKind::Begin, 100001)).empty(), "a second begin starts nothing");
}

void startTimeouts() {
    const Config c = audit();
    for (int step = 0; step < 3; ++step) {
        Lifecycle lc;
        std::uint64_t now = 0;
        react(lc, c, at(EventKind::Begin, now));
        for (int i = 0; i < step; ++i) react(lc, c, at(EventKind::StepDone, now += 1000));
        const std::string name = "start step " + std::to_string(step + 1);
        expect(react(lc, c, at(EventKind::Tick, now + 5000)).empty(), name + ": at 5000 ms it still waits");
        expect(react(lc, c, at(EventKind::Tick, now + 5001)) == kStopAllExit1, name + ": after 5000 ms everything stops, exit 1");
        expect(react(lc, c, at(EventKind::StepDone, now + 5002)).empty(), name + ": a late step-done starts nothing");
        expect(react(lc, c, at(EventKind::Tick, now + 9000)).empty(), name + ": and nothing follows");
    }
}

void failuresDuringStart() {
    const Config c = audit();
    {
        Lifecycle lc;
        react(lc, c, at(EventKind::Begin, 0));
        expect(react(lc, c, at(EventKind::SpawnFailed, 1, Role::Supervisor)) == kStopAllExit1, "supervisor cannot be started: exit 1");
    }
    {
        Lifecycle lc;
        react(lc, c, at(EventKind::Begin, 0));
        react(lc, c, at(EventKind::StepDone, 30));
        expect(react(lc, c, at(EventKind::ChildExited, 40, Role::HandSim)) == kStopAllExit1,
               "hand-sim ends before the run started: exit 1");
    }
    {
        Lifecycle lc;
        react(lc, c, at(EventKind::Begin, 0));
        react(lc, c, at(EventKind::StepDone, 30));
        react(lc, c, at(EventKind::StepDone, 60));
        expect(react(lc, c, at(EventKind::SpawnFailed, 61, Role::Resmgr)) == kStopAllExit1, "emg-resmgr cannot be started: exit 1");
    }
    {
        Lifecycle lc;
        react(lc, c, at(EventKind::Begin, 0));
        expect(react(lc, c, at(EventKind::RestartRequest, 5)).empty(), "a restart request during the start sends nothing");
        expect(lc.phase == Phase::AwaitName, "and the start goes on");
    }
}

void classifierRespawn() {
    const Config c = audit();
    Lifecycle lc = up(c);
    expect(react(lc, c, at(EventKind::ChildExited, 1000, Role::Classifier)).empty(), "classifier ended: nothing at once");
    expect(react(lc, c, at(EventKind::Tick, 1299)).empty(), "nothing before the delay is over");
    expect(react(lc, c, at(EventKind::Tick, 1300)) == "spawn classifier 2; authorize classifier",
           "after 300 ms classifier 2 is started and authorized");
    expect(react(lc, c, at(EventKind::Tick, 1310)).empty(), "one respawn per exit");

    // Two more in a row; the second ends before it ever ran (its spawn failed).
    react(lc, c, at(EventKind::ChildExited, 2000, Role::Classifier));
    expect(react(lc, c, at(EventKind::Tick, 2300)) == "spawn classifier 3; authorize classifier", "then number 3");
    react(lc, c, at(EventKind::SpawnFailed, 2301, Role::Classifier));
    expect(react(lc, c, at(EventKind::Tick, 2600)).empty(), "a failed spawn waits the full delay again");
    expect(react(lc, c, at(EventKind::Tick, 2601)) == "spawn classifier 4; authorize classifier", "then number 4");

    Config slow = audit();
    slow.respawnMs = 1000;
    Lifecycle ls = up(slow);
    react(ls, slow, at(EventKind::ChildExited, 500, Role::Classifier));
    expect(react(ls, slow, at(EventKind::Tick, 1499)).empty(), "-c 1000: nothing at 999 ms");
    expect(react(ls, slow, at(EventKind::Tick, 1500)) == "spawn classifier 2; authorize classifier", "-c 1000: respawn at 1000 ms");
}

void otherChildren() {
    const Config c = audit();
    for (Role role : {Role::HandSim, Role::Resmgr}) {
        Lifecycle lc = up(c);
        const std::string name = program(role);
        expect(react(lc, c, at(EventKind::ChildExited, 1000, role)).empty(), name + " ended: nothing is started or stopped");
        expect(react(lc, c, at(EventKind::Tick, 5000)).empty(), name + " ended: nothing later either");
        expect(lc.phase == Phase::Up, name + " ended: the launcher goes on");
        // The classifier is still looked after.
        react(lc, c, at(EventKind::ChildExited, 6000, Role::Classifier));
        expect(react(lc, c, at(EventKind::Tick, 6300)) == "spawn classifier 2; authorize classifier",
               name + " ended: the classifier is still started again");
    }
    Lifecycle lc = up(c);
    react(lc, c, at(EventKind::ChildExited, 900, Role::Classifier));
    expect(react(lc, c, at(EventKind::ChildExited, 1000, Role::Supervisor)) == kStopAllExit1, "supervisor ended: the others stop, exit 1");
    expect(react(lc, c, at(EventKind::Tick, 1300)).empty(), "supervisor ended: the pending respawn is dropped");
}

void restartRequests() {
    const Config c = audit();
    gRestartAllowed = true;
    Lifecycle lc = up(c);
    expect(show(handle(lc, c, at(EventKind::RestartRequest, 1000))) == "restart", "one request, one restart");
    expect(show(handle(lc, c, at(EventKind::Tick, 1010))).empty(), "and nothing after it");
    // FAILED is the supervisor's state after force loss; the launcher holds no copy of it and
    // passes the request on all the same.
    handle(lc, c, at(EventKind::ChildExited, 2000, Role::HandSim));
    expect(show(handle(lc, c, at(EventKind::RestartRequest, 3000))) == "restart", "also after hand-sim ended (run FAILED): one restart");
    expect(show(handle(lc, c, at(EventKind::RestartRequest, 3001))) == "restart", "a second request, a second restart");
    // A restart request does not cut a pending respawn short or cancel it.
    handle(lc, c, at(EventKind::ChildExited, 4000, Role::Classifier));
    expect(show(handle(lc, c, at(EventKind::RestartRequest, 4100))) == "restart", "restart while a respawn is pending");
    expect(show(handle(lc, c, at(EventKind::Tick, 4300))) == "spawn classifier 2; authorize classifier", "the respawn still comes on time");
    gRestartAllowed = false;
}

void stopRequests() {
    const Config c = audit();
    {
        Lifecycle lc = up(c);
        expect(react(lc, c, at(EventKind::StopRequest, 1000)) == kCleanStop,
               "stop: classifier, emg-resmgr, hand-sim, then quit and the supervisor's status");
        expect(react(lc, c, at(EventKind::ChildExited, 1001, Role::Classifier)).empty(), "after stop: an exit starts nothing");
        expect(react(lc, c, at(EventKind::ChildExited, 1002, Role::Supervisor)).empty(), "after stop: the supervisor's exit is not a failure");
        expect(react(lc, c, at(EventKind::Tick, 5000)).empty(), "after stop: no respawn");
        expect(react(lc, c, at(EventKind::StopRequest, 5001)).empty(), "a second stop does nothing");
    }
    {
        Lifecycle lc = up(c);
        react(lc, c, at(EventKind::ChildExited, 1000, Role::Classifier));
        expect(react(lc, c, at(EventKind::StopRequest, 1100)) == kCleanStop, "stop during a pending respawn");
        expect(react(lc, c, at(EventKind::Tick, 1300)).empty(), "the pending respawn does not happen");
        expect(react(lc, c, at(EventKind::Tick, 9000)).empty(), "nor later");
        expect(lc.classifiers == 1, "no classifier 2 was counted");
    }
    {
        Lifecycle lc;
        react(lc, c, at(EventKind::Begin, 0));
        react(lc, c, at(EventKind::StepDone, 30));
        expect(react(lc, c, at(EventKind::StopRequest, 40)) == kCleanStop, "stop during the start");
        expect(react(lc, c, at(EventKind::StepDone, 50)).empty(), "the start does not go on");
        expect(react(lc, c, at(EventKind::Tick, 6000)).empty(), "and no start timeout follows");
    }
}

void argumentLists() {
    const Config a = audit();
    expect(join(childArgs(a, Role::Supervisor, 0)) == "supervisor -o logs/run", "audit: supervisor gets -o");
    expect(join(childArgs(a, Role::HandSim, 0)) == "hand-sim -r logs/run.force.1.sent", "audit: hand-sim record");
    expect(join(childArgs(a, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg -j replay.joins", "audit: emg-resmgr file and joins");
    expect(join(childArgs(a, Role::Classifier, 1)) == "classifier -r logs/run.producer.1.sent -w logs/run.producer.1.windows",
           "audit: classifier 1 records");
    expect(join(childArgs(a, Role::Classifier, 12)) == "classifier -r logs/run.producer.12.sent -w logs/run.producer.12.windows",
           "audit: classifier 12 records");

    Config d = audit();
    d.prefix.clear();
    expect(!auditRun(d) && auditRun(a), "no prefix is a demo run");
    expect(join(childArgs(d, Role::Supervisor, 0)) == "supervisor", "demo: supervisor gets no -o");
    expect(join(childArgs(d, Role::HandSim, 0)) == "hand-sim", "demo: hand-sim gets no record");
    expect(join(childArgs(d, Role::Classifier, 3)) == "classifier", "demo: classifier gets no record");
    expect(join(childArgs(d, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg -j replay.joins", "demo: emg-resmgr unchanged");
    d.joins.clear();
    expect(join(childArgs(d, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg", "no joins file: no -j");

    // -t goes to hand-sim only, unchanged, after the record option; demo runs too.
    Config t = audit();
    t.telemetry = "10.0.2.2:9200";
    expect(join(childArgs(t, Role::HandSim, 0)) == "hand-sim -r logs/run.force.1.sent -t 10.0.2.2:9200",
           "audit with -t: hand-sim gets it after its record");
    expect(join(childArgs(t, Role::Supervisor, 0)) == "supervisor -o logs/run" &&
               join(childArgs(t, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg -j replay.joins" &&
               join(childArgs(t, Role::Classifier, 1)) == join(childArgs(a, Role::Classifier, 1)),
           "-t changes no other child's arguments");
    t.prefix.clear();
    expect(join(childArgs(t, Role::HandSim, 0)) == "hand-sim -t 10.0.2.2:9200", "demo with -t: hand-sim gets only -t");

    // The decisions are the same in a demo run.
    Lifecycle lc = up(d);
    react(lc, d, at(EventKind::ChildExited, 1000, Role::Classifier));
    expect(react(lc, d, at(EventKind::Tick, 1300)) == "spawn classifier 2; authorize classifier", "demo: same respawn");
}

}  // namespace

int main() {
    startOrder();
    startTimeouts();
    failuresDuringStart();
    classifierRespawn();
    otherChildren();
    restartRequests();
    stopRequests();
    argumentLists();
    // Outside restartRequests() no reaction held a restart; say so once more over the whole record.
    expect(gAll.find("restart") == std::string::npos, "no restart in any reaction without a request");
    if (failures != 0) {
        printf("launcher_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("launcher_test: %d expectation(s) hold\n", checks);
    return 0;
}
