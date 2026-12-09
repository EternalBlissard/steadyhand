#include "lifecycle.h"

namespace steadyhand::launch {

namespace {

Action spawn(Role role, int number = 0) {
    Action a;
    a.kind = ActionKind::Spawn;
    a.role = role;
    a.number = number;
    return a;
}

Action authorize(Role role) {
    Action a;
    a.kind = ActionKind::Authorize;
    a.role = role;
    return a;
}

Action wait(Await what) {
    Action a;
    a.kind = ActionKind::Wait;
    a.await = what;
    return a;
}

Action stop(Role role) {
    Action a;
    a.kind = ActionKind::Stop;
    a.role = role;
    return a;
}

Action plain(ActionKind kind) {
    Action a;
    a.kind = kind;
    return a;
}

Action say(const std::string& text) {
    Action a;
    a.kind = ActionKind::Say;
    a.text = text;
    return a;
}

// Readers of /dev/emg first, then the stream, then the force source.
void stopSenders(std::vector<Action>& out) {
    out.push_back(stop(Role::Classifier));
    out.push_back(stop(Role::Resmgr));
    out.push_back(stop(Role::HandSim));
}

// Something the launcher cannot go on from: everything ends and the launcher exits 1.
std::vector<Action> fail(Lifecycle& lc, const std::string& why) {
    std::vector<Action> out;
    lc.phase = Phase::Stopped;
    lc.respawnPending = false;
    out.push_back(say(why + ": stopping everything"));
    stopSenders(out);
    out.push_back(stop(Role::Supervisor));
    Action exit = plain(ActionKind::Exit);
    exit.exitCode = 1;
    out.push_back(exit);
    return out;
}

void startClassifier(Lifecycle& lc, std::vector<Action>& out) {
    out.push_back(spawn(Role::Classifier, ++lc.classifiers));
    out.push_back(authorize(Role::Classifier));
}

void scheduleRespawn(Lifecycle& lc, const Config& cfg, std::uint64_t nowMs) {
    lc.respawnPending = true;
    lc.respawnAtMs = nowMs + cfg.respawnMs;
}

Action reply(control::Reason reason) {
    Action a;
    a.kind = ActionKind::Reply;
    a.reason = reason;
    return a;
}

// The first rule a control request fails, or None. Changes nothing.
control::Reason verdict(const Lifecycle& lc, const Event& ev) {
    using control::Reason;
    if (lc.phase != Phase::Up) return Reason::StartNotComplete;
    if (!ev.view.haveStatus || ev.view.ageMs > control::kControlStatusMaxAgeMs) return Reason::NoFreshStatus;
    if (ev.runId != ev.view.runId) return Reason::NotCurrentRun;
    switch (ev.action) {
        case control::Action::Restart:
            if (ev.view.run != msg::Run::Failed) return Reason::RunNotFailed;
            if (lc.restartSent && lc.restartSentFor == ev.runId) return Reason::AlreadySent;
            return Reason::None;
        case control::Action::KillClassifier:
            if (ev.classifier != static_cast<std::uint32_t>(lc.classifiers)) return Reason::NotCurrentClassifier;
            if (lc.respawnPending) return Reason::NoClassifier;
            return Reason::None;
    }
    return Reason::UnknownAction;
}

bool starting(Phase p) { return p == Phase::AwaitName || p == Phase::AwaitRunning || p == Phase::AwaitEmg; }

const char* stepName(Phase p) {
    switch (p) {
        case Phase::AwaitName: return "the supervisor did not attach its name";
        case Phase::AwaitRunning: return "no run started on hand-sim's force";
        case Phase::AwaitEmg: return "emg-resmgr did not attach /dev/emg";
        default: return "start";
    }
}

}  // namespace

const char* program(Role role) {
    switch (role) {
        case Role::Supervisor: return "supervisor";
        case Role::HandSim: return "hand-sim";
        case Role::Resmgr: return "emg-resmgr";
        case Role::Classifier: return "classifier";
    }
    return "";
}

std::vector<std::string> childArgs(const Config& c, Role role, int number) {
    std::vector<std::string> args = {program(role)};
    switch (role) {
        case Role::Supervisor:
            if (auditRun(c)) args.insert(args.end(), {"-o", c.prefix});
            break;
        case Role::HandSim:
            if (auditRun(c)) args.insert(args.end(), {"-r", c.prefix + ".force.1.sent"});
            if (!c.telemetry.empty()) args.insert(args.end(), {"-t", c.telemetry});
            break;
        case Role::Resmgr:
            args.insert(args.end(), {"-f", c.emgFile});
            if (!c.joins.empty()) args.insert(args.end(), {"-j", c.joins});
            break;
        case Role::Classifier:
            if (auditRun(c)) {
                const std::string base = c.prefix + ".producer." + std::to_string(number);
                args.insert(args.end(), {"-r", base + ".sent", "-w", base + ".windows"});
            }
            break;
    }
    return args;
}

std::vector<Action> handle(Lifecycle& lc, const Config& cfg, const Event& ev) {
    std::vector<Action> out;
    if (lc.phase == Phase::Stopped) {
        // Every control request gets its answer, also one that arrives after a stop.
        if (ev.kind == EventKind::ControlRequest) out.push_back(reply(verdict(lc, ev)));
        return out;
    }

    switch (ev.kind) {
        case EventKind::Begin:
            if (lc.phase != Phase::Idle) break;
            out.push_back(spawn(Role::Supervisor));
            out.push_back(wait(Await::SupervisorName));
            lc.phase = Phase::AwaitName;
            lc.stepDeadlineMs = ev.nowMs + cfg.startTimeoutMs;
            break;

        case EventKind::StepDone:
            if (lc.phase == Phase::AwaitName) {
                out.push_back(spawn(Role::HandSim));
                out.push_back(authorize(Role::HandSim));
                out.push_back(wait(Await::RunRunning));
                lc.phase = Phase::AwaitRunning;
                lc.stepDeadlineMs = ev.nowMs + cfg.startTimeoutMs;
            } else if (lc.phase == Phase::AwaitRunning) {
                out.push_back(spawn(Role::Resmgr));
                out.push_back(wait(Await::EmgPath));
                lc.phase = Phase::AwaitEmg;
                lc.stepDeadlineMs = ev.nowMs + cfg.startTimeoutMs;
            } else if (lc.phase == Phase::AwaitEmg) {
                startClassifier(lc, out);
                lc.phase = Phase::Up;
            }
            break;

        case EventKind::Tick:
            if (starting(lc.phase) && ev.nowMs > lc.stepDeadlineMs) {
                return fail(lc, std::string(stepName(lc.phase)) + " in " + std::to_string(cfg.startTimeoutMs) + " ms");
            }
            if (lc.phase == Phase::Up && lc.respawnPending && ev.nowMs >= lc.respawnAtMs) {
                lc.respawnPending = false;
                startClassifier(lc, out);
            }
            break;

        case EventKind::ChildExited:
        case EventKind::SpawnFailed: {
            const bool exited = ev.kind == EventKind::ChildExited;
            if (ev.role == Role::Supervisor) {
                return fail(lc, exited ? "the supervisor ended" : "the supervisor could not be started");
            }
            if (ev.role == Role::Classifier) {
                // The only child that is started again. The run goes on meanwhile; the
                // supervisor's deadline covers the gap.
                if (lc.phase == Phase::Up) scheduleRespawn(lc, cfg, ev.nowMs);
                break;
            }
            // hand-sim or emg-resmgr. Never started again: force loss must fail visibly.
            if (lc.phase != Phase::Up) {
                return fail(lc, std::string(program(ev.role)) + (exited ? " ended during the start" : " could not be started"));
            }
            out.push_back(say(std::string(program(ev.role)) + " is not started again"));
            break;
        }

        case EventKind::ControlRequest: {
            const control::Reason reason = verdict(lc, ev);
            out.push_back(reply(reason));
            if (reason != control::Reason::None) break;
            if (ev.action == control::Action::Restart) {
                lc.restartSent = true;
                lc.restartSentFor = ev.runId;
                out.push_back(plain(ActionKind::SendRestart));
            } else {
                Action kill = plain(ActionKind::Kill);
                kill.role = Role::Classifier;
                out.push_back(kill);
            }
            break;
        }

        case EventKind::StopRequest:
            lc.phase = Phase::Stopped;
            lc.respawnPending = false;
            stopSenders(out);
            out.push_back(plain(ActionKind::SendQuit));
            out.push_back(plain(ActionKind::ExitWithSupervisor));
            break;
    }
    return out;
}

}  // namespace steadyhand::launch
