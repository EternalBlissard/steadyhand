// Host tests for the launcher's policy (launcher/lifecycle.cpp): start order, start
// timeouts, which child is started again and when, restart, kill, freeze, sensor fault, CPU load and stop requests, the
// argument lists of an audit run and a demo run; and the record of started children with the
// verdict on each of its lines (parseRecord, orphanVerdict).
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
            case ActionKind::Reply:
                one = a.reason == steadyhand::control::Reason::None
                          ? "accepted"
                          : std::string("rejected: ") + steadyhand::control::reasonText(a.reason);
                break;
            case ActionKind::Kill: one = std::string("kill ") + program(a.role); break;
            case ActionKind::Freeze: one = std::string("freeze ") + program(a.role); break;
            case ActionKind::Thaw: one = std::string("thaw ") + program(a.role); break;
            case ActionKind::SensorFault: one = "sensor fault " + std::to_string(a.number); break;
            case ActionKind::SpawnLoad: one = "spawn load"; break;
            case ActionKind::StopLoad: one = "stop load"; break;
            case ActionKind::SpawnRogue: one = "spawn rogue " + std::to_string(a.number); break;
            case ActionKind::KillRogue: one = "kill rogue"; break;
            case ActionKind::StopRogue: one = "stop rogue"; break;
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

using steadyhand::msg::Run;

// The launcher's view of the supervisor's status: run `runId` in state `run`, reply `ageMs` old.
StatusView view(std::uint32_t runId, Run run, std::uint64_t ageMs = 5) {
    StatusView v;
    v.haveStatus = true;
    v.ageMs = ageMs;
    v.runId = runId;
    v.run = run;
    return v;
}
StatusView failed(std::uint32_t runId, std::uint64_t ageMs = 5) { return view(runId, Run::Failed, ageMs); }
StatusView running(std::uint32_t runId, std::uint64_t ageMs = 5) { return view(runId, Run::Running, ageMs); }

Event restartOf(std::uint32_t runId, std::uint64_t nowMs, const StatusView& v) {
    Event e;
    e.kind = EventKind::ControlRequest;
    e.nowMs = nowMs;
    e.action = steadyhand::control::Action::Restart;
    e.runId = runId;
    e.view = v;
    return e;
}

Event killOf(std::uint32_t runId, std::uint32_t classifier, std::uint64_t nowMs, const StatusView& v) {
    Event e = restartOf(runId, nowMs, v);
    e.action = steadyhand::control::Action::KillClassifier;
    e.classifier = classifier;
    return e;
}

Event freezeOf(std::uint32_t runId, std::uint32_t classifier, std::uint64_t nowMs, const StatusView& v) {
    Event e = killOf(runId, classifier, nowMs, v);
    e.action = steadyhand::control::Action::FreezeClassifier;
    return e;
}

Event sensorOf(steadyhand::control::Action action, std::uint32_t runId, std::uint64_t nowMs, const StatusView& v) {
    Event e = restartOf(runId, nowMs, v);
    e.action = action;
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
    expect(react(lc, c, at(EventKind::StepDone, 60)) == "spawn emg-resmgr; authorize emg-resmgr; wait emg",
           "then emg-resmgr, named as the source right after its spawn and before /dev/emg is awaited");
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
        expect(react(lc, c, restartOf(1, 5, failed(1))) == "rejected: start not complete",
               "a restart request during the start is rejected and sends nothing");
        expect(react(lc, c, killOf(1, 0, 6, running(1))) == "rejected: start not complete",
               "a kill request during the start is rejected");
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
    auto ask = [&](const Event& e) { return show(handle(lc, c, e)); };

    // The rules in order; the first that fails names the reason.
    expect(ask(restartOf(1, 1000, StatusView{})) == "rejected: no fresh status", "no status yet: rejected");
    expect(ask(restartOf(1, 1000, failed(1, 501))) == "rejected: no fresh status", "a status 501 ms old: rejected");
    expect(ask(restartOf(2, 1000, failed(1, 501))) == "rejected: no fresh status", "the status age is judged before the run id");
    expect(ask(restartOf(2, 1000, failed(1))) == "rejected: not the current run", "another run id: rejected");
    expect(ask(restartOf(0, 1000, failed(1))) == "rejected: not the current run", "run id 0: rejected");
    expect(ask(restartOf(1, 1000, running(1))) == "rejected: run not failed", "a Running run is not restarted");
    expect(ask(restartOf(1, 1000, view(1, Run::WaitingForForce))) == "rejected: run not failed", "nor a waiting one");
    expect(ask(restartOf(2, 1000, running(1))) == "rejected: not the current run", "the run id is judged before the run state");
    expect(!lc.restartSent, "no rejected request is remembered");

    expect(ask(restartOf(1, 2000, failed(1, 500))) == "accepted; restart", "Failed, status exactly 500 ms old: reply, then one restart");
    expect(ask(at(EventKind::Tick, 2010)).empty(), "and nothing after it");
    expect(ask(restartOf(1, 2020, failed(1))) == "rejected: already sent", "the same run id again: no second restart");
    expect(ask(restartOf(1, 9000, failed(1))) == "rejected: already sent", "nor later");

    // The run changed: the old id is refused, the new one passes once it has Failed.
    expect(ask(restartOf(1, 3000, running(2))) == "rejected: not the current run", "run 2 is on: run 1 is no longer the current run");
    expect(ask(restartOf(2, 3000, running(2))) == "rejected: run not failed", "run 2 Running: not restarted");
    expect(ask(restartOf(2, 3100, failed(2))) == "accepted; restart", "run 2 Failed: one restart");
    expect(ask(restartOf(2, 3101, failed(2))) == "rejected: already sent", "and only one");

    // hand-sim's end does not change the rule; the launcher holds no copy of the run state.
    handle(lc, c, at(EventKind::ChildExited, 4000, Role::HandSim));
    expect(ask(restartOf(3, 4100, failed(3))) == "accepted; restart", "after hand-sim ended, run 3 Failed: one restart");
    // A restart request does not cut a pending respawn short or cancel it.
    handle(lc, c, at(EventKind::ChildExited, 5000, Role::Classifier));
    expect(ask(restartOf(4, 5100, failed(4))) == "accepted; restart", "restart while a respawn is pending");
    expect(ask(at(EventKind::Tick, 5300)) == "spawn classifier 2; authorize classifier", "the respawn still comes on time");

    // After a stop a request is still answered, and nothing is done.
    handle(lc, c, at(EventKind::StopRequest, 6000));
    expect(ask(restartOf(5, 6100, failed(5))) == "rejected: start not complete", "after stop: answered, rejected");
    gRestartAllowed = false;
}

void killRequests() {
    const Config c = audit();
    Lifecycle lc = up(c);
    expect(react(lc, c, killOf(1, 1, 1000, StatusView{})) == "rejected: no fresh status", "kill: no status, rejected");
    expect(react(lc, c, killOf(1, 1, 1000, running(1, 501))) == "rejected: no fresh status", "kill: status 501 ms old, rejected");
    expect(react(lc, c, killOf(2, 1, 1000, running(1))) == "rejected: not the current run", "kill: another run id, rejected");
    expect(react(lc, c, killOf(1, 2, 1000, running(1))) == "rejected: not the current classifier", "kill: a number not yet used");
    expect(react(lc, c, killOf(1, 0, 1000, running(1))) == "rejected: not the current classifier", "kill: number 0");
    expect(react(lc, c, killOf(1, 1, 1000, running(1, 500))) == "accepted; kill classifier",
           "kill of classifier 1 in run 1: reply, then the kill");
    expect(lc.classifiers == 1 && !lc.respawnPending, "the kill itself changes no record; the end is seen like any other");

    // The classifier's end is seen: until the next one runs there is none to kill.
    react(lc, c, at(EventKind::ChildExited, 1010, Role::Classifier));
    expect(react(lc, c, killOf(1, 1, 1020, running(1))) == "rejected: no classifier", "kill during a pending respawn");
    expect(react(lc, c, at(EventKind::Tick, 1310)) == "spawn classifier 2; authorize classifier", "the respawn is as always");
    expect(react(lc, c, killOf(1, 1, 1400, running(1))) == "rejected: not the current classifier", "kill with the old number");
    expect(react(lc, c, killOf(1, 2, 1400, running(1))) == "accepted; kill classifier", "kill with the new number");
    // The run state does not matter for a kill: a Failed run's classifier may be ended too.
    react(lc, c, at(EventKind::ChildExited, 1410, Role::Classifier));
    react(lc, c, at(EventKind::Tick, 1710));
    expect(react(lc, c, killOf(1, 3, 1800, failed(1))) == "accepted; kill classifier", "kill in a Failed run");
    expect(react(lc, c, at(EventKind::Tick, 1810)).empty(), "a kill starts nothing by itself");
}

void freezeRequests() {
    const Config c = audit();
    expect(c.freezeMs == 1000, "the freeze lasts 1000 ms unless -z says otherwise");
    {
        Lifecycle idle;
        expect(react(idle, c, freezeOf(1, 1, 10, running(1))) == "rejected: start not complete", "freeze before the start is complete");
        Lifecycle lc = up(c);
        expect(react(lc, c, freezeOf(1, 1, 1000, StatusView{})) == "rejected: no fresh status", "freeze: no status, rejected");
        expect(react(lc, c, freezeOf(1, 1, 1000, running(1, 501))) == "rejected: no fresh status", "freeze: status 501 ms old");
        expect(react(lc, c, freezeOf(2, 1, 1000, running(1))) == "rejected: not the current run", "freeze: another run id");
        expect(react(lc, c, freezeOf(1, 2, 1000, running(1))) == "rejected: not the current classifier", "freeze: a number not yet used");
        expect(react(lc, c, freezeOf(1, 0, 1000, running(1))) == "rejected: not the current classifier", "freeze: number 0");
        expect(!lc.frozen, "a rejected freeze changes nothing");
        expect(react(lc, c, freezeOf(1, 1, 1000, running(1, 500))) == "accepted; freeze classifier",
               "freeze of classifier 1 in run 1: reply first, then the stop");
        expect(lc.frozen && lc.thawAtMs == 2000, "the continue is due freezeMs after the request");
        expect(react(lc, c, freezeOf(1, 1, 1010, running(1))) == "rejected: already frozen", "a second freeze during the first");
        expect(lc.thawAtMs == 2000, "and it does not move the continue");
        expect(react(lc, c, at(EventKind::Tick, 1010)).empty() && react(lc, c, at(EventKind::Tick, 1999)).empty(),
               "ticks before the time: nothing");
        expect(react(lc, c, at(EventKind::Tick, 2000)) == "thaw classifier", "the tick at the time: one continue");
        expect(!lc.frozen && react(lc, c, at(EventKind::Tick, 2010)).empty() && react(lc, c, at(EventKind::Tick, 9000)).empty(),
               "and no second continue");
        expect(lc.classifiers == 1 && !lc.respawnPending, "over the whole freeze: same classifier, no respawn, no authorization");
        expect(react(lc, c, freezeOf(1, 1, 2100, running(1))) == "accepted; freeze classifier", "after the continue a freeze is accepted again");
        expect(lc.thawAtMs == 3100, "with its own time");
        // The run's state is not a rule, as for the kill.
        react(lc, c, at(EventKind::Tick, 3100));
        expect(react(lc, c, freezeOf(1, 1, 3200, failed(1))) == "accepted; freeze classifier", "freeze in a Failed run");
    }
    {   // A kill is accepted during a freeze; the classifier's end ends the freeze without a continue.
        Lifecycle lc = up(c);
        react(lc, c, freezeOf(1, 1, 1000, running(1)));
        expect(react(lc, c, killOf(1, 1, 1100, running(1))) == "accepted; kill classifier", "kill of a frozen classifier");
        expect(lc.frozen, "the kill request itself does not end the freeze: the end of the process does");
        react(lc, c, at(EventKind::ChildExited, 1110, Role::Classifier));
        expect(!lc.frozen && lc.respawnPending, "the classifier ended while frozen: freeze over, respawn scheduled");
        expect(react(lc, c, freezeOf(1, 1, 1200, running(1))) == "rejected: no classifier", "freeze during a pending respawn");
        expect(react(lc, c, at(EventKind::Tick, 1410)) == "spawn classifier 2; authorize classifier", "the respawn is as always");
        expect(react(lc, c, at(EventKind::Tick, 2000)).empty() && react(lc, c, at(EventKind::Tick, 2010)).empty(),
               "no continue at the old freeze's time: classifier 2 was never stopped");
        expect(react(lc, c, freezeOf(1, 1, 2100, running(1))) == "rejected: not the current classifier", "freeze with the old number");
        expect(react(lc, c, freezeOf(1, 2, 2100, running(1))) == "accepted; freeze classifier", "freeze with the new number");
    }
    {   // A stop request during a freeze: SIGKILL with the others, no continue.
        Lifecycle lc = up(c);
        react(lc, c, freezeOf(1, 1, 1000, running(1)));
        expect(react(lc, c, at(EventKind::StopRequest, 1500)) == kCleanStop, "stop during a freeze: the clean stop");
        expect(!lc.frozen && react(lc, c, at(EventKind::Tick, 2000)).empty() && react(lc, c, at(EventKind::Tick, 9000)).empty(),
               "and no continue afterwards");
        expect(react(lc, c, freezeOf(1, 1, 2100, running(1))) == "rejected: start not complete", "after stop: freeze answered, rejected");
    }
    {   // A fatal end during a freeze.
        Lifecycle lc = up(c);
        react(lc, c, freezeOf(1, 1, 1000, running(1)));
        expect(react(lc, c, at(EventKind::ChildExited, 1500, Role::Supervisor)) == kStopAllExit1, "the supervisor ends during a freeze");
        expect(!lc.frozen && react(lc, c, at(EventKind::Tick, 2000)).empty(), "and no continue afterwards");
    }
    {   // -z
        Config z = audit();
        z.freezeMs = 100;
        Lifecycle lc = up(z);
        react(lc, z, freezeOf(1, 1, 1000, running(1)));
        expect(react(lc, z, at(EventKind::Tick, 1099)).empty() && react(lc, z, at(EventKind::Tick, 1100)) == "thaw classifier",
               "the continue follows cfg.freezeMs");
    }
    namespace ctl = steadyhand::control;
    expect(ctl::knownAction(3) && !ctl::knownAction(0) &&
               std::string(ctl::actionName(ctl::Action::FreezeClassifier)) == "freeze-classifier" &&
               static_cast<int>(ctl::Reason::AlreadyFrozen) == 9,
           "control.h: action 3 is freeze-classifier, reason 9 is already frozen");
}

void sensorRequests() {
    namespace ctl = steadyhand::control;
    const ctl::Action noise = ctl::Action::SensorNoise, flat = ctl::Action::SensorFlatline;
    const Config c = audit();
    expect(ctl::kSensorFaultHops == 40 && ctl::kSensorFaultCountedMs == 2500, "a sensor fault is 40 hops and counts as running for 2500 ms");
    {
        Lifecycle idle;
        expect(react(idle, c, sensorOf(noise, 1, 10, running(1))) == "rejected: start not complete", "noise before the start is complete");
        Lifecycle lc = up(c);
        expect(react(lc, c, sensorOf(flat, 1, 1000, StatusView{})) == "rejected: no fresh status", "flatline: no status, rejected");
        expect(react(lc, c, sensorOf(flat, 1, 1000, running(1, 501))) == "rejected: no fresh status", "flatline: status 501 ms old");
        expect(react(lc, c, sensorOf(flat, 2, 1000, running(1))) == "rejected: not the current run", "flatline: another run id");
        expect(react(lc, c, sensorOf(noise, 0, 1000, running(1))) == "rejected: not the current run", "noise: run id 0");
        expect(lc.sensorFaultUntilMs == 0, "a rejected sensor fault changes nothing");
        expect(react(lc, c, sensorOf(flat, 1, 1000, running(1, 500))) == "accepted; sensor fault 2",
               "flatline in run 1: reply first, then the one action, mode 2");
        expect(lc.sensorFaultUntilMs == 3500, "it counts as running for 2500 ms from the request");
        expect(react(lc, c, sensorOf(noise, 1, 1000, running(1))) == "rejected: sensor fault active", "noise at once: one sensor fault at a time");
        expect(react(lc, c, sensorOf(flat, 1, 3499, running(1))) == "rejected: sensor fault active", "flatline 2499 ms later: still counted");
        expect(lc.sensorFaultUntilMs == 3500, "a rejected one does not move the time");
        expect(react(lc, c, sensorOf(flat, 2, 2000, running(1))) == "rejected: not the current run",
               "the run rule comes before the sensor fault rule");
        expect(react(lc, c, at(EventKind::Tick, 2000)).empty() && react(lc, c, at(EventKind::Tick, 3500)).empty() &&
                   react(lc, c, at(EventKind::Tick, 9000)).empty(),
               "the launcher does nothing to end a sensor fault: no action on any tick");
        expect(react(lc, c, sensorOf(noise, 1, 3500, running(1))) == "accepted; sensor fault 1", "noise 2500 ms later: accepted, mode 1");
        expect(lc.sensorFaultUntilMs == 6000, "with its own time");
        // The run's state is not a rule.
        expect(react(lc, c, sensorOf(flat, 1, 6000, failed(1))) == "accepted; sensor fault 2", "flatline in a Failed run");
        expect(lc.classifiers == 1 && !lc.respawnPending && !lc.frozen && !lc.restartSent,
               "a sensor fault touches no classifier and sends no restart");
    }
    {   // A freeze and a pending respawn are not rules, and a sensor fault is none for them.
        Lifecycle lc = up(c);
        react(lc, c, freezeOf(1, 1, 1000, running(1)));
        expect(react(lc, c, sensorOf(flat, 1, 1100, running(1))) == "accepted; sensor fault 2", "flatline during a freeze");
        expect(lc.frozen && lc.thawAtMs == 2000 && react(lc, c, at(EventKind::Tick, 2000)) == "thaw classifier",
               "the freeze goes on and ends as always");
        expect(react(lc, c, killOf(1, 1, 2100, running(1))) == "accepted; kill classifier" &&
                   react(lc, c, freezeOf(1, 1, 2100, running(1))) == "accepted; freeze classifier",
               "kill and freeze are accepted while a sensor fault counts as running");
        react(lc, c, at(EventKind::ChildExited, 2110, Role::Classifier));
        expect(lc.respawnPending && react(lc, c, sensorOf(noise, 1, 3600, running(1))) == "accepted; sensor fault 1",
               "noise during a pending respawn (the classifier field is not looked at)");
        Event withNumber = sensorOf(noise, 1, 6100, running(1));
        withNumber.classifier = 77;
        expect(react(lc, c, withNumber) == "accepted; sensor fault 1", "a classifier number in a sensor request is ignored");
    }
    {   // After a stop: answered, rejected, nothing done.
        Lifecycle lc = up(c);
        react(lc, c, at(EventKind::StopRequest, 1500));
        expect(react(lc, c, sensorOf(flat, 1, 1600, running(1))) == "rejected: start not complete", "after stop: flatline answered, rejected");
    }
    expect(ctl::knownAction(4) && ctl::knownAction(5) &&
               std::string(ctl::actionName(noise)) == "noise" && std::string(ctl::actionName(flat)) == "flatline" &&
               static_cast<int>(ctl::Reason::SensorFaultActive) == 10 &&
               std::string(ctl::reasonText(ctl::Reason::SensorFaultActive)) == "sensor fault active" &&
               ctl::sensorMode(noise) == 1 && ctl::sensorMode(flat) == 2 && ctl::sensorMode(ctl::Action::Restart) == 0 &&
               sizeof(ctl::Request) == 12 && sizeof(ctl::Reply) == 4,
           "control.h: actions 4 noise and 5 flatline, reason 10 is sensor fault active; request 12 bytes, reply 4");
}

// The CPU load (`flood`): one at a time, started only for a request that names the current
// run, never signalled outside a stop.
void loadRequests() {
    namespace ctl = steadyhand::control;
    const ctl::Action flood = ctl::Action::CpuLoad;
    const Config c = audit();
    {
        Lifecycle idle;
        expect(react(idle, c, sensorOf(flood, 1, 10, running(1))) == "rejected: start not complete", "flood before the start is complete");
        Lifecycle lc = up(c);
        expect(react(lc, c, sensorOf(flood, 1, 1000, StatusView{})) == "rejected: no fresh status", "flood: no status, rejected");
        expect(react(lc, c, sensorOf(flood, 1, 1000, running(1, 501))) == "rejected: no fresh status", "flood: status 501 ms old");
        expect(react(lc, c, sensorOf(flood, 2, 1000, running(1))) == "rejected: not the current run", "flood: another run id");
        expect(!lc.loadAlive, "a rejected flood changes nothing");
        expect(react(lc, c, sensorOf(flood, 1, 1000, running(1, 500))) == "accepted; spawn load", "flood in run 1: reply first, then the one spawn");
        expect(lc.loadAlive, "the load counts as alive from the request");
        expect(react(lc, c, sensorOf(flood, 1, 1010, running(1))) == "rejected: load active", "a second flood at once: load active");
        expect(react(lc, c, sensorOf(flood, 1, 9000, running(1))) == "rejected: load active",
               "and still 8 s later: time does not end it for the launcher, only collecting it does");
        expect(react(lc, c, sensorOf(flood, 2, 1500, running(1))) == "rejected: not the current run", "the run rule comes before the load rule");
        expect(react(lc, c, at(EventKind::Tick, 2000)).empty() && react(lc, c, at(EventKind::Tick, 3500)).empty() &&
                   react(lc, c, at(EventKind::Tick, 9000)).empty(),
               "the launcher does nothing to end a load: no action on any tick");
        expect(react(lc, c, at(EventKind::LoadGone, 3010)).empty() && !lc.loadAlive, "the load was collected: nothing to do, none alive");
        expect(react(lc, c, sensorOf(flood, 1, 3020, running(1))) == "accepted; spawn load", "then the next flood is accepted");
        react(lc, c, at(EventKind::LoadGone, 3030));
        expect(!lc.loadAlive && react(lc, c, sensorOf(flood, 1, 3040, running(1))) == "accepted; spawn load",
               "a load that could not be started (LoadGone at once) does not block the next");
        react(lc, c, at(EventKind::LoadGone, 5100));
        // The run's state is not a rule.
        expect(react(lc, c, sensorOf(flood, 1, 6000, failed(1))) == "accepted; spawn load", "flood in a Failed run");
        expect(lc.classifiers == 1 && !lc.respawnPending && !lc.frozen && !lc.restartSent && lc.sensorFaultUntilMs == 0,
               "a load touches no classifier, sends no restart and is no sensor fault");
    }
    {   // A freeze, a sensor fault and a pending respawn are not rules, and the load is none for them.
        Lifecycle lc = up(c);
        react(lc, c, freezeOf(1, 1, 1000, running(1)));
        react(lc, c, sensorOf(ctl::Action::SensorNoise, 1, 1050, running(1)));
        expect(react(lc, c, sensorOf(flood, 1, 1100, running(1))) == "accepted; spawn load", "flood during a freeze and a sensor fault");
        expect(lc.frozen && react(lc, c, at(EventKind::Tick, 2000)) == "thaw classifier", "the freeze goes on and ends as always");
        expect(react(lc, c, killOf(1, 1, 2100, running(1))) == "accepted; kill classifier" &&
                   react(lc, c, freezeOf(1, 1, 2100, running(1))) == "accepted; freeze classifier",
               "kill and freeze are accepted while a load is alive");
        react(lc, c, at(EventKind::ChildExited, 2110, Role::Classifier));
        expect(react(lc, c, at(EventKind::Tick, 2410)) == "spawn classifier 2; authorize classifier", "the respawn happens while a load is alive");
        react(lc, c, at(EventKind::LoadGone, 3100));
        react(lc, c, at(EventKind::ChildExited, 3200, Role::Classifier));
        Event withNumber = sensorOf(flood, 1, 3210, running(1));
        withNumber.classifier = 77;
        expect(lc.respawnPending && react(lc, c, withNumber) == "accepted; spawn load",
               "flood during a pending respawn; a classifier number in the request is ignored");
    }
    {   // A stop ends a load that still runs, first; one that was collected is not named.
        Lifecycle lc = up(c);
        react(lc, c, sensorOf(flood, 1, 1000, running(1)));
        expect(react(lc, c, at(EventKind::StopRequest, 1500)) == std::string("stop load; ") + kCleanStop, "stop during a load: the load first");
        expect(!lc.loadAlive && react(lc, c, sensorOf(flood, 1, 1600, running(1))) == "rejected: start not complete",
               "after stop: flood answered, rejected");
        expect(react(lc, c, at(EventKind::LoadGone, 1700)).empty(), "after stop: a late LoadGone does nothing");
        Lifecycle done = up(c);
        react(done, c, sensorOf(flood, 1, 1000, running(1)));
        react(done, c, at(EventKind::LoadGone, 3010));
        expect(react(done, c, at(EventKind::StopRequest, 4000)) == kCleanStop, "stop after the load ended: no stop load");
        Lifecycle fatal = up(c);
        react(fatal, c, sensorOf(flood, 1, 1000, running(1)));
        expect(react(fatal, c, at(EventKind::ChildExited, 1200, Role::Supervisor)) == std::string("stop load; ") + kStopAllExit1,
               "the supervisor ends during a load: the load is stopped with the others");
    }
    expect(ctl::knownAction(6) && !ctl::knownAction(0) && std::string(ctl::actionName(flood)) == "flood" &&
               static_cast<int>(flood) == 6 && static_cast<int>(ctl::Reason::LoadActive) == 11 &&
               std::string(ctl::reasonText(ctl::Reason::LoadActive)) == "load active" && !ctl::sensorAction(flood) &&
               ctl::sensorMode(flood) == 0 && ctl::kLoadMs == 2000 && ctl::kLoadBoundMs == 2500 && ctl::kLoadBoundMs > ctl::kLoadMs,
           "control.h: action 6 is flood, reason 11 is load active; the load is 2000 ms with its own bound at 2500 ms");
    expect(std::string(kLoadProgram) == "cpu-load" && loadSched().priority == 15 && loadSched().cpu == 1 &&
               loadSched().priority > schedFor(Role::Classifier).priority && loadSched().cpu == schedFor(Role::Classifier).cpu &&
               loadSched().priority < schedFor(Role::HandSim).priority && loadSched().priority < schedFor(Role::Resmgr).priority &&
               schedProblem(loadSched(), 2, 1, 255).empty() && !schedProblem(loadSched(), 1, 1, 255).empty(),
           "the load: program cpu-load, FIFO 15 on CPU 1: above the classifier on its CPU, below hand-sim, emg-resmgr and the supervisor");
}

// The rogue (`rogue`): one at a time, started only for a request that names the current run,
// killed once if not collected by the bound, and in a stop.
void rogueRequests() {
    namespace ctl = steadyhand::control;
    const ctl::Action rogue = ctl::Action::Rogue;
    const Config c = audit();
    {
        Lifecycle idle;
        expect(react(idle, c, sensorOf(rogue, 1, 10, running(1))) == "rejected: start not complete", "rogue before the start is complete");
        Lifecycle lc = up(c);
        expect(react(lc, c, sensorOf(rogue, 1, 1000, StatusView{})) == "rejected: no fresh status", "rogue: no status, rejected");
        expect(react(lc, c, sensorOf(rogue, 1, 1000, running(1, 501))) == "rejected: no fresh status", "rogue: status 501 ms old");
        expect(react(lc, c, sensorOf(rogue, 2, 1000, running(1))) == "rejected: not the current run", "rogue: another run id");
        expect(!lc.rogueAlive && lc.rogues == 0, "a rejected rogue changes nothing");
        expect(react(lc, c, sensorOf(rogue, 1, 1000, running(1, 500))) == "accepted; spawn rogue 1", "rogue in run 1: reply first, then the one spawn");
        expect(lc.rogueAlive && lc.rogueKillAtMs == 1000 + ctl::kRogueBoundMs, "the rogue counts as alive from the request, its bound from there");
        expect(react(lc, c, sensorOf(rogue, 1, 1010, running(1))) == "rejected: rogue active", "a second rogue at once: rogue active");
        expect(react(lc, c, sensorOf(rogue, 2, 1020, running(1))) == "rejected: not the current run", "the run rule comes before the rogue rule");
        expect(react(lc, c, at(EventKind::Tick, 1500)).empty() && react(lc, c, at(EventKind::Tick, 1999)).empty(),
               "before the bound: no action on a tick");
        expect(react(lc, c, at(EventKind::RogueGone, 1100)).empty() && !lc.rogueAlive, "the rogue was collected: nothing to do, none alive");
        expect(react(lc, c, at(EventKind::Tick, 2000)).empty() && react(lc, c, at(EventKind::Tick, 9000)).empty(),
               "a collected rogue is never killed, whatever the time");
        expect(react(lc, c, sensorOf(rogue, 1, 3000, running(1))) == "accepted; spawn rogue 2", "then the next rogue is accepted, number 2");
        // The bound: one kill, and the rogue stays alive for the launcher until it is collected.
        expect(react(lc, c, at(EventKind::Tick, 3999)).empty(), "999 ms after the request: nothing");
        expect(react(lc, c, at(EventKind::Tick, 4000)) == "kill rogue", "1000 ms after the request and not collected: kill rogue");
        expect(react(lc, c, at(EventKind::Tick, 4010)).empty() && react(lc, c, at(EventKind::Tick, 9000)).empty(), "the kill is given once");
        expect(lc.rogueAlive && react(lc, c, sensorOf(rogue, 1, 4020, running(1))) == "rejected: rogue active",
               "killed but not collected: still rogue active");
        react(lc, c, at(EventKind::RogueGone, 4030));
        expect(!lc.rogueAlive && react(lc, c, sensorOf(rogue, 1, 4040, running(1))) == "accepted; spawn rogue 3", "collected: the next is accepted");
        expect(!lc.rogueKillSent && react(lc, c, at(EventKind::Tick, 5039)).empty() && react(lc, c, at(EventKind::Tick, 5040)) == "kill rogue",
               "the next rogue has its own bound and its own one kill");
        react(lc, c, at(EventKind::RogueGone, 5050));
        react(lc, c, sensorOf(rogue, 1, 5060, running(1)));
        react(lc, c, at(EventKind::RogueGone, 5060));
        expect(!lc.rogueAlive && react(lc, c, sensorOf(rogue, 1, 5070, running(1))) == "accepted; spawn rogue 5",
               "a rogue that could not be started (RogueGone at once) does not block the next");
        react(lc, c, at(EventKind::RogueGone, 5100));
        // The run's state is not a rule.
        expect(react(lc, c, sensorOf(rogue, 1, 6000, failed(1))) == "accepted; spawn rogue 6", "rogue in a Failed run");
        expect(lc.classifiers == 1 && !lc.respawnPending && !lc.frozen && !lc.restartSent && lc.sensorFaultUntilMs == 0 && !lc.loadAlive,
               "a rogue touches no classifier, sends no restart, is no sensor fault and no load");
    }
    {   // A freeze, a sensor fault, a load and a pending respawn are not rules, and the rogue is none for them.
        Lifecycle lc = up(c);
        react(lc, c, freezeOf(1, 1, 1000, running(1)));
        react(lc, c, sensorOf(ctl::Action::SensorNoise, 1, 1050, running(1)));
        react(lc, c, sensorOf(ctl::Action::CpuLoad, 1, 1060, running(1)));
        expect(react(lc, c, sensorOf(rogue, 1, 1100, running(1))) == "accepted; spawn rogue 1", "rogue during a freeze, a sensor fault and a load");
        expect(lc.frozen && react(lc, c, at(EventKind::Tick, 2000)) == "thaw classifier", "the freeze goes on and ends as always");
        expect(react(lc, c, at(EventKind::Tick, 2100)) == "kill rogue", "the rogue's bound is kept beside it");
        expect(react(lc, c, killOf(1, 1, 2110, running(1))) == "accepted; kill classifier" &&
                   react(lc, c, sensorOf(ctl::Action::CpuLoad, 1, 2110, running(1))) == "rejected: load active",
               "a kill is accepted and the load rule is the load's own while a rogue is alive");
        react(lc, c, at(EventKind::ChildExited, 2120, Role::Classifier));
        react(lc, c, at(EventKind::RogueGone, 2130));
        Event withNumber = sensorOf(rogue, 1, 2140, running(1));
        withNumber.classifier = 77;
        expect(lc.respawnPending && react(lc, c, withNumber) == "accepted; spawn rogue 2",
               "rogue during a pending respawn; a classifier number in the request is ignored");
        expect(react(lc, c, at(EventKind::Tick, 2420)) == "spawn classifier 2; authorize classifier", "the respawn happens while a rogue is alive");
        expect(lc.loadAlive && react(lc, c, at(EventKind::LoadGone, 3100)).empty() && lc.rogueAlive, "the load's end is not the rogue's");
    }
    {   // A stop ends a rogue that still runs, after a load and before the classifier.
        Lifecycle lc = up(c);
        react(lc, c, sensorOf(rogue, 1, 1000, running(1)));
        expect(react(lc, c, at(EventKind::StopRequest, 1500)) == std::string("stop rogue; ") + kCleanStop, "stop with a rogue alive: the rogue first");
        expect(!lc.rogueAlive && react(lc, c, sensorOf(rogue, 1, 1600, running(1))) == "rejected: start not complete",
               "after stop: rogue answered, rejected");
        expect(react(lc, c, at(EventKind::RogueGone, 1700)).empty() && react(lc, c, at(EventKind::Tick, 2100)).empty(),
               "after stop: a late RogueGone does nothing and no kill comes at the bound");
        Lifecycle done = up(c);
        react(done, c, sensorOf(rogue, 1, 1000, running(1)));
        react(done, c, at(EventKind::RogueGone, 1100));
        expect(react(done, c, at(EventKind::StopRequest, 4000)) == kCleanStop, "stop after the rogue ended: no stop rogue");
        Lifecycle both = up(c);
        react(both, c, sensorOf(ctl::Action::CpuLoad, 1, 1000, running(1)));
        react(both, c, sensorOf(rogue, 1, 1000, running(1)));
        expect(react(both, c, at(EventKind::StopRequest, 1200)) == std::string("stop load; stop rogue; ") + kCleanStop,
               "stop with a load and a rogue alive: both, then the children");
        Lifecycle fatal = up(c);
        react(fatal, c, sensorOf(rogue, 1, 1000, running(1)));
        expect(react(fatal, c, at(EventKind::ChildExited, 1200, Role::Supervisor)) == std::string("stop rogue; ") + kStopAllExit1,
               "the supervisor ends with a rogue alive: the rogue is stopped with the others");
        Lifecycle killed = up(c);
        react(killed, c, sensorOf(rogue, 1, 1000, running(1)));
        react(killed, c, at(EventKind::Tick, 2000));
        expect(react(killed, c, at(EventKind::StopRequest, 2005)) == std::string("stop rogue; ") + kCleanStop,
               "stop after the bound's kill and before the collection: stop rogue all the same");
    }
    expect(ctl::knownAction(7) && !ctl::knownAction(8) && !ctl::knownAction(0) && std::string(ctl::actionName(rogue)) == "rogue" &&
               static_cast<int>(rogue) == 7 && static_cast<int>(ctl::Reason::RogueActive) == 12 &&
               std::string(ctl::reasonText(ctl::Reason::RogueActive)) == "rogue active" && !ctl::sensorAction(rogue) &&
               ctl::sensorMode(rogue) == 0 && ctl::kRogueBoundMs == 1000 && std::string(ctl::kRogueName) == "steadyhand/rogue-attempt" &&
               std::string(ctl::kRogueName) != ctl::kLauncherName,
           "control.h: action 7 is rogue, 8 unknown, reason 12 is rogue active; bound 1000 ms; the fixed name is not the launcher's");
    expect(std::string(kRogueProgram) == "rogue" && join(rogueArgs(4711)) == "rogue 4711 steadyhand/rogue-attempt" &&
               rogueOutputFile(c, 3) == "logs/run.rogue.3" && rogueOutputFile(Config{}, 3).empty(),
           "the rogue: program rogue, arguments hand-sim's pid and the fixed name; output <prefix>.rogue.<n> in an audit run, none in a demo run");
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
    expect(join(childArgs(a, Role::Supervisor, 0)) == "supervisor -o logs/run", "audit: supervisor gets -o and no -u: receipts are required");
    expect(join(childArgs(a, Role::HandSim, 0)) == "hand-sim -r logs/run.force.1.sent -m logs/run.force.1.meas",
           "audit: hand-sim send record and measurement record");
    expect(join(childArgs(a, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg -j replay.joins -R -r logs/run.source.1.sent",
           "audit: emg-resmgr file, joins, -R and its registration record");
    expect(join(childArgs(a, Role::Classifier, 1)) == "classifier -r logs/run.producer.1.sent -w logs/run.producer.1.windows",
           "audit: classifier 1 records");
    expect(join(childArgs(a, Role::Classifier, 12)) == "classifier -r logs/run.producer.12.sent -w logs/run.producer.12.windows",
           "audit: classifier 12 records");

    Config d = audit();
    d.prefix.clear();
    expect(!auditRun(d) && auditRun(a), "no prefix is a demo run");
    expect(join(childArgs(d, Role::Supervisor, 0)) == "supervisor", "demo: supervisor gets no option: receipts are required");
    expect(join(childArgs(d, Role::HandSim, 0)) == "hand-sim", "demo: hand-sim gets no record");
    expect(join(childArgs(d, Role::Classifier, 3)) == "classifier", "demo: classifier gets no record");
    expect(join(childArgs(d, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg -j replay.joins -R", "demo: emg-resmgr registers, no record");
    d.joins.clear();
    expect(join(childArgs(d, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg -R", "no joins file: no -j");

    // -t goes to hand-sim only, unchanged, after the record options; demo runs too.
    Config t = audit();
    t.telemetry = "10.0.2.2:9200";
    expect(join(childArgs(t, Role::HandSim, 0)) == "hand-sim -r logs/run.force.1.sent -m logs/run.force.1.meas -t 10.0.2.2:9200",
           "audit with -t: hand-sim gets it after its records");
    expect(join(childArgs(t, Role::Supervisor, 0)) == "supervisor -o logs/run" &&
               join(childArgs(t, Role::Resmgr, 0)) == "emg-resmgr -f replay.emg -j replay.joins -R -r logs/run.source.1.sent" &&
               join(childArgs(t, Role::Classifier, 1)) == join(childArgs(a, Role::Classifier, 1)),
           "-t changes no other child's arguments");
    t.prefix.clear();
    expect(join(childArgs(t, Role::HandSim, 0)) == "hand-sim -t 10.0.2.2:9200", "demo with -t: hand-sim gets only -t");

    // The decisions are the same in a demo run.
    Lifecycle lc = up(d);
    react(lc, d, at(EventKind::ChildExited, 1000, Role::Classifier));
    expect(react(lc, d, at(EventKind::Tick, 1300)) == "spawn classifier 2; authorize classifier", "demo: same respawn");
}

// The plan as one string: "<label> <pid>: end|gone|left", in the order of the plan.
std::string show(const OrphanPlan& plan) {
    if (plan.badRecord) return "BAD";
    std::string s;
    for (const Orphan& o : plan.lines) {
        const char* v = o.verdict == OrphanVerdict::End ? "end" : o.verdict == OrphanVerdict::AlreadyGone ? "gone" : "left";
        s += (s.empty() ? "" : "; ") + orphanLabel(o.rec) + " " + std::to_string(o.rec.pid) + ": " + v;
    }
    return s;
}

Observed seen(std::int32_t pid, std::uint64_t startTime) {
    Observed o;
    o.pid = pid;
    o.alive = true;
    o.haveStartTime = true;
    o.startTime = startTime;
    return o;
}

Observed absent(std::int32_t pid) {
    Observed o;
    o.pid = pid;
    return o;
}

void orphanRecords() {
    const std::string header = std::string(kRecordHeader) + "\n";
    // The four lines a launcher writes, in its start order.
    const std::string four = header + recordLine({Role::Supervisor, 0, 101, 5000}) + recordLine({Role::HandSim, 0, 102, 5001}) +
                             recordLine({Role::Resmgr, 0, 103, 5002}) + recordLine({Role::Classifier, 1, 104, 5003});
    expect(four == "steadyhand-children 1\nsupervisor 0 101 5000\nhand-sim 0 102 5001\nemg-resmgr 0 103 5002\nclassifier 1 104 5003\n",
           "record: the text of four started children");
    const std::vector<Observed> all = {seen(101, 5000), seen(102, 5001), seen(103, 5002), seen(104, 5003)};
    const std::int32_t self = 900;

    const Record r4 = parseRecord(four);
    expect(!r4.bad && r4.listed.size() == 4, "record: four lines are four listed children");
    expect(show(orphanVerdict(r4, all, self)) == "classifier 1 104: end; emg-resmgr 103: end; hand-sim 102: end; supervisor 101: end",
           "orphans: all four are ended, senders first and the supervisor last");

    // A classifier that was collected and its successor.
    const Record respawned = parseRecord(four + goneLine(104) + recordLine({Role::Classifier, 2, 105, 6000}));
    expect(!respawned.bad && respawned.listed.size() == 4, "record: a gone line cancels its child");
    expect(show(orphanVerdict(respawned, {seen(101, 5000), seen(102, 5001), seen(103, 5002), seen(104, 7777), seen(105, 6000)}, self)) ==
               "classifier 2 105: end; emg-resmgr 103: end; hand-sim 102: end; supervisor 101: end",
           "orphans: the collected classifier is not in the plan, whatever has its pid now");
    // The same pid given out again by the kernel to a later child of the same launcher.
    const Record again = parseRecord(four + goneLine(104) + recordLine({Role::Classifier, 2, 104, 6000}));
    expect(!again.bad && again.listed.size() == 4 && again.listed[3].startTime == 6000, "record: a pid may be listed again after its gone line");

    // One process is no longer there.
    expect(show(orphanVerdict(r4, {seen(101, 5000), absent(102), seen(103, 5002), seen(104, 5003)}, self)) ==
               "classifier 1 104: end; emg-resmgr 103: end; hand-sim 102: gone; supervisor 101: end",
           "orphans: a pid with no process is already gone");
    // The pid is in use by another process.
    expect(show(orphanVerdict(r4, {seen(101, 5000), seen(102, 5001), seen(103, 9999), seen(104, 5003)}, self)) ==
               "classifier 1 104: end; emg-resmgr 103: left; hand-sim 102: end; supervisor 101: end",
           "orphans: a pid whose start time differs is not that process and is left alone");
    Observed unread = seen(101, 5000);
    unread.haveStartTime = false;
    expect(show(orphanVerdict(r4, {unread, seen(102, 5001), seen(103, 5002)}, self)) ==
               "classifier 1 104: left; emg-resmgr 103: end; hand-sim 102: end; supervisor 101: left",
           "orphans: no start time read, or no observation at all: left alone");
    expect(show(orphanVerdict(r4, all, 103)) == "classifier 1 104: end; emg-resmgr 103: left; hand-sim 102: end; supervisor 101: end",
           "orphans: the asking launcher's own pid is left alone even when the start time agrees");

    // Records that list nothing.
    expect(!parseRecord("").bad && parseRecord("").listed.empty(), "record: no bytes at all lists nothing");
    expect(!parseRecord(header).bad && parseRecord(header).listed.empty(), "record: the header alone lists nothing");
    expect(show(orphanVerdict(parseRecord(header), all, self)).empty(), "orphans: nothing listed, nothing in the plan");
    const Record allGone = parseRecord(four + goneLine(104) + goneLine(103) + goneLine(102) + goneLine(101));
    expect(!allGone.bad && allGone.listed.empty(), "record: every child collected lists nothing");

    // Bad records: nothing is ended, also not the lines that are well formed.
    struct Bad {
        const char* what;
        std::string text;
    };
    std::string many = header;
    for (int i = 0; i < 65; ++i) many += recordLine({Role::Classifier, i + 1, 200 + i, 1});
    std::string most = header;
    for (int i = 0; i < 64; ++i) most += recordLine({Role::Classifier, i + 1, 200 + i, 1});
    const Bad bad[] = {
        {"another header", "steadyhand-children 2\n" + four.substr(header.size())},
        {"no header", four.substr(header.size())},
        {"an unknown role", four + "producer 0 106 1\n"},
        {"a torn last line", four.substr(0, four.size() - 3)},
        {"a last line without its newline", four.substr(0, four.size() - 1)},
        {"65 lines", many},
        {"three fields", four + "classifier 2 105\n"},
        {"five fields", four + "classifier 2 105 1 1\n"},
        {"two spaces", header + "supervisor 0  101 5000\n"},
        {"an empty line", four + "\n"},
        {"a signed pid", header + "supervisor 0 -101 5000\n"},
        {"pid 1", header + "supervisor 0 1 5000\n"},
        {"pid 0", header + "supervisor 0 0 5000\n"},
        {"a pid beyond 31 bits", header + "supervisor 0 2147483648 5000\n"},
        {"a start time beyond 64 bits", header + "supervisor 0 101 18446744073709551616\n"},
        {"letters in a number", header + "supervisor 0 101 5000x\n"},
        {"a classifier without a number", header + "classifier 0 104 5003\n"},
        {"a numbered supervisor", header + "supervisor 1 101 5000\n"},
        {"a pid listed twice", four + "classifier 2 104 6000\n"},
        {"gone for an unlisted pid", four + "gone 555\n"},
        {"gone twice", four + "gone 104\ngone 104\n"},
        {"gone with a third field", four + "gone 104 1\n"},
        {"a carriage return", header + "supervisor 0 101 5000\r\n"},
    };
    for (const Bad& b : bad) {
        const Record r = parseRecord(b.text);
        const OrphanPlan plan = orphanVerdict(r, all, self);
        expect(r.bad && r.listed.empty() && !r.why.empty() && plan.badRecord && plan.lines.empty(),
               std::string("bad record, nothing ended: ") + b.what);
    }
    expect(!parseRecord(most).bad && parseRecord(most).listed.size() == 64, "record: 64 lines are still a record");
    expect(!parseRecord(header + "supervisor 0 101 18446744073709551615\n").bad, "record: the largest start time is read");
    expect(orphanLabel({Role::Classifier, 3, 9, 0}) == "classifier 3" && orphanLabel({Role::Resmgr, 0, 9, 0}) == "emg-resmgr",
           "orphans: the label names the classifier's number");
}

// The scheduling table: the order the plan fixes, the rows the launcher uses, and a row this
// machine cannot apply.
void schedulingTable() {
    namespace sc = steadyhand::sched;
    expect(sc::kSupervisor.priority > sc::kEmgResmgr.priority && sc::kEmgResmgr.priority > sc::kHandSim.priority &&
               sc::kHandSim.priority > sc::kLoad.priority && sc::kLoad.priority > sc::kClassifier.priority &&
               sc::kClassifier.priority > sc::kLauncher.priority && sc::kLauncher.priority > sc::kTelemetry.priority &&
               sc::kTelemetry.priority == sc::kFaultctl.priority,
           "sched: supervisor > emg-resmgr > hand-sim > load slot > classifier > launcher > telemetry = faultctl");
    expect(sc::kLoad.cpu == sc::kClassifier.cpu && sc::kLauncher.cpu == sc::kNotPinned && sc::kSupervisor.cpu != sc::kClassifier.cpu &&
               sc::kHandSim.cpu == sc::kSupervisor.cpu && sc::kTelemetry.cpu == sc::kHandSim.cpu,
           "sched: the load slot is on the classifier's CPU, the launcher is not pinned, supervisor and hand-sim are elsewhere");
    expect(schedFor(Role::Supervisor).priority == 40 && schedFor(Role::Supervisor).cpu == 0 && schedFor(Role::Resmgr).priority == 30 &&
               schedFor(Role::Resmgr).cpu == 1 && schedFor(Role::HandSim).priority == 20 && schedFor(Role::HandSim).cpu == 0 &&
               schedFor(Role::Classifier).priority == 10 && schedFor(Role::Classifier).cpu == 1,
           "sched: each child's row");
    for (const Role r : {Role::Supervisor, Role::HandSim, Role::Resmgr, Role::Classifier})
        expect(schedProblem(schedFor(r), 2, 1, 255).empty(), std::string("sched: a 2-CPU machine can apply the row of ") + program(r));
    expect(schedProblem(sc::kLauncher, 2, 1, 255).empty() && schedProblem(sc::kLauncher, 1, 1, 255).empty(),
           "sched: a row that is not pinned needs no particular CPU");
    expect(schedProblem({10, 7}, 2, 1, 255) == "CPU 7 does not exist: this machine has 2 (0..1)", "sched: CPU 7 of 2 is refused, with the reason");
    expect(!schedProblem({10, 2}, 2, 1, 255).empty() && schedProblem({10, 1}, 2, 1, 255).empty() && !schedProblem({10, -2}, 2, 1, 255).empty() &&
               !schedProblem(sc::kClassifier, 1, 1, 255).empty() && !schedProblem({10, 64}, 128, 1, 255).empty(),
           "sched: the first CPU that does not exist is refused, the last that does is not; a 64-bit run mask ends at CPU 63");
    expect(schedProblem({0, 0}, 2, 1, 255) == "priority 0 is outside FIFO's 1..255" && !schedProblem({256, sc::kNotPinned}, 2, 1, 255).empty() &&
               schedProblem({255, 0}, 2, 1, 255).empty() && !schedProblem({40, 0}, 2, 1, 39).empty(),
           "sched: a priority outside the policy's range is refused");
    expect(schedText(sc::kEmgResmgr) == "FIFO priority 30, CPU 1" && schedText(sc::kLauncher) == "FIFO priority 8, not pinned",
           "sched: the text of a row");
}

// The names are those of qnx/image/secpol/steadyhand.secpol; a test per role, the launcher's
// own and the load's, and no two alike.
void policyTypes() {
    expect(std::string(typeFor(Role::Supervisor)) == "sh_supervisor_t", "type: the supervisor is started as sh_supervisor_t");
    expect(std::string(typeFor(Role::HandSim)) == "sh_handsim_t", "type: hand-sim is started as sh_handsim_t");
    expect(std::string(typeFor(Role::Resmgr)) == "sh_resmgr_t", "type: emg-resmgr is started as sh_resmgr_t");
    expect(std::string(typeFor(Role::Classifier)) == "sh_classifier_t", "type: the classifier is started as sh_classifier_t");
    expect(std::string(kLauncherType) == "sh_launcher_t", "type: the launcher's own is sh_launcher_t");
    expect(std::string(kLoadType) == "sh_load_t", "type: the CPU load is started as sh_load_t");
    expect(std::string(kFaultctlType) == "sh_faultctl_t", "type: faultctl's own is sh_faultctl_t");
    const std::vector<std::string> all = {typeFor(Role::Supervisor), typeFor(Role::HandSim), typeFor(Role::Resmgr),
                                          typeFor(Role::Classifier), kLauncherType, kLoadType, kFaultctlType};
    bool distinct = true;
    for (std::size_t i = 0; i < all.size(); ++i)
        for (std::size_t k = i + 1; k < all.size(); ++k) distinct = distinct && all[i] != all[k];
    expect(distinct, "type: seven programs, seven different types");
    // Who may ask a control request: the caller's type id against faultctl's, nothing else.
    namespace ctl = steadyhand::control;
    expect(static_cast<int>(ctl::Reason::CallerNotFaultctl) == 13 &&
               std::string(ctl::reasonText(ctl::Reason::CallerNotFaultctl)) == "caller's type is not faultctl's",
           "control.h: reason 13 is caller's type is not faultctl's");
    expect(callerVerdict(7, 7) == ctl::Reason::None, "caller: faultctl's type id goes on to the request's own rules");
    expect(callerVerdict(0, 7) == ctl::Reason::CallerNotFaultctl, "caller: an untyped caller (type 0) is refused");
    expect(callerVerdict(5, 7) == ctl::Reason::CallerNotFaultctl && callerVerdict(1, 7) == ctl::Reason::CallerNotFaultctl,
           "caller: a pipeline type's id, the launcher's own included, is refused");
    expect(callerVerdict(7, 0) == ctl::Reason::CallerNotFaultctl && callerVerdict(0xffffffffu, 7) == ctl::Reason::CallerNotFaultctl,
           "caller: only the looked-up id counts, not a particular number");
}

// Only the classifier is started under a user id of its own; its two record files of an
// audit run are the only ones the launcher hands over.
void credentials() {
    const Cred c = credFor(Role::Classifier);
    expect(c.set && c.uid == kClassifierUid && c.gid == kClassifierGid && c.uid == 2001 && c.gid == 2001,
           "cred: the classifier is started as user 2001, group 2001");
    expect(!credFor(Role::Supervisor).set && !credFor(Role::HandSim).set && !credFor(Role::Resmgr).set,
           "cred: the supervisor, hand-sim and emg-resmgr keep the launcher's ids");
    Config a;
    a.prefix = "logs/run";
    const std::vector<std::string> files = ownedRecordFiles(a, Role::Classifier, 3);
    expect(files.size() == 2 && files[0] == "logs/run.producer.3.sent" && files[1] == "logs/run.producer.3.windows",
           "cred: an audit run's classifier owns its send record and its window record");
    const std::vector<std::string> args = childArgs(a, Role::Classifier, 3);
    expect(args.size() == 5 && args[2] == files[0] && args[4] == files[1], "cred: the owned files are the ones the classifier is told to write");
    expect(ownedRecordFiles(a, Role::Supervisor, 1).empty() && ownedRecordFiles(a, Role::HandSim, 1).empty() &&
               ownedRecordFiles(a, Role::Resmgr, 1).empty(),
           "cred: no other role has a file handed over");
    expect(ownedRecordFiles(Config{}, Role::Classifier, 1).empty(), "cred: a demo run hands over no file");
}

}  // namespace

int main() {
    schedulingTable();
    policyTypes();
    credentials();
    startOrder();
    startTimeouts();
    failuresDuringStart();
    classifierRespawn();
    otherChildren();
    restartRequests();
    killRequests();
    freezeRequests();
    sensorRequests();
    loadRequests();
    rogueRequests();
    stopRequests();
    argumentLists();
    orphanRecords();
    // Outside restartRequests() no reaction held a restart; say so once more over the whole record.
    expect(gAll.find("restart") == std::string::npos, "no restart in any reaction without a request");
    if (failures != 0) {
        printf("launcher_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("launcher_test: %d expectation(s) hold\n", checks);
    return 0;
}
