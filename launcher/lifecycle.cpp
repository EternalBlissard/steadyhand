#include "lifecycle.h"

#include <algorithm>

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

// A load and a rogue that still run first, then readers of /dev/emg, the stream, the force source.
void stopSenders(Lifecycle& lc, std::vector<Action>& out) {
    if (lc.loadAlive) out.push_back(plain(ActionKind::StopLoad));
    lc.loadAlive = false;
    if (lc.rogueAlive) out.push_back(plain(ActionKind::StopRogue));
    lc.rogueAlive = false;
    out.push_back(stop(Role::Classifier));
    out.push_back(stop(Role::Resmgr));
    out.push_back(stop(Role::HandSim));
}

// Something the launcher cannot go on from: everything ends and the launcher exits 1.
std::vector<Action> fail(Lifecycle& lc, const std::string& why) {
    std::vector<Action> out;
    lc.phase = Phase::Stopped;
    lc.respawnPending = false;
    lc.frozen = false;   // the stop below is SIGKILL, which ends a stopped process too
    out.push_back(say(why + ": stopping everything"));
    stopSenders(lc, out);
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

Action onClassifier(ActionKind kind) {
    Action a;
    a.kind = kind;
    a.role = Role::Classifier;
    return a;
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
        case control::Action::FreezeClassifier:
            if (ev.classifier != static_cast<std::uint32_t>(lc.classifiers)) return Reason::NotCurrentClassifier;
            if (lc.respawnPending) return Reason::NoClassifier;
            if (lc.frozen) return Reason::AlreadyFrozen;
            return Reason::None;
        case control::Action::SensorNoise:
        case control::Action::SensorFlatline:
            if (ev.nowMs < lc.sensorFaultUntilMs) return Reason::SensorFaultActive;
            return Reason::None;
        case control::Action::CpuLoad:
            if (lc.loadAlive) return Reason::LoadActive;
            return Reason::None;
        case control::Action::Rogue:
            if (lc.rogueAlive) return Reason::RogueActive;
            return Reason::None;
    }
    return Reason::UnknownAction;
}

bool starting(Phase p) { return p == Phase::AwaitName || p == Phase::AwaitRunning || p == Phase::AwaitEmg; }

// An unsigned decimal of digits only that fits 64 bits.
bool parseNumber(const std::string& s, std::uint64_t& out) {
    if (s.empty() || s.size() > 20) return false;
    std::uint64_t v = 0;
    for (const char ch : s) {
        if (ch < '0' || ch > '9') return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
        if (v > (UINT64_MAX - digit) / 10) return false;
        v = v * 10 + digit;
    }
    out = v;
    return true;
}

bool parsePid(const std::string& s, std::int32_t& out) {
    std::uint64_t v = 0;
    if (!parseNumber(s, v) || v < 2 || v > static_cast<std::uint64_t>(INT32_MAX)) return false;
    out = static_cast<std::int32_t>(v);
    return true;
}

bool parseRole(const std::string& s, Role& out) {
    for (const Role r : {Role::Supervisor, Role::HandSim, Role::Resmgr, Role::Classifier}) {
        if (s == program(r)) {
            out = r;
            return true;
        }
    }
    return false;
}

std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> out(1);
    for (const char ch : line) {
        if (ch == ' ') out.emplace_back();
        else out.back() += ch;
    }
    return out;
}

Record badRecord(const std::string& why) {
    Record r;
    r.bad = true;
    r.why = why;
    return r;
}

// Senders first, the supervisor last.
int endRank(Role role) {
    switch (role) {
        case Role::Classifier: return 0;
        case Role::Resmgr: return 1;
        case Role::HandSim: return 2;
        case Role::Supervisor: return 3;
    }
    return 3;
}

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
            // No -u: source receipts are required, the supervisor's default.
            if (auditRun(c)) args.insert(args.end(), {"-o", c.prefix});
            break;
        case Role::HandSim:
            // Audit run: its send record and, next to it, its measurement record.
            if (auditRun(c)) {
                args.insert(args.end(), {"-r", c.prefix + ".force.1.sent", "-m", c.prefix + ".force.1.meas"});
            }
            if (!c.telemetry.empty()) args.insert(args.end(), {"-t", c.telemetry});
            break;
        case Role::Resmgr:
            args.insert(args.end(), {"-f", c.emgFile});
            if (!c.joins.empty()) args.insert(args.end(), {"-j", c.joins});
            // -R: register each window with the supervisor (the launcher names this child as
            // the source). Audit run: its record of the registrations.
            args.push_back("-R");
            if (auditRun(c)) args.insert(args.end(), {"-r", c.prefix + ".source.1.sent"});
            break;
        case Role::Classifier:
            if (auditRun(c)) {
                const std::vector<std::string> files = ownedRecordFiles(c, role, number);
                args.insert(args.end(), {"-r", files[0], "-w", files[1]});
            }
            break;
    }
    return args;
}

sched::Entry schedFor(Role role) {
    switch (role) {
        case Role::Supervisor: return sched::kSupervisor;
        case Role::HandSim: return sched::kHandSim;
        case Role::Resmgr: return sched::kEmgResmgr;
        case Role::Classifier: return sched::kClassifier;
    }
    return sched::kClassifier;   // not reached: the lowest row of the data path
}

const char* typeFor(Role role) {
    switch (role) {
        case Role::Supervisor: return "sh_supervisor_t";
        case Role::HandSim: return "sh_handsim_t";
        case Role::Resmgr: return "sh_resmgr_t";
        case Role::Classifier: return "sh_classifier_t";
    }
    return "";   // not reached; no policy has a type of this name, so the spawn would fail
}

control::Reason callerVerdict(std::uint32_t callerType, std::uint32_t faultctlType) {
    return callerType == faultctlType ? control::Reason::None : control::Reason::CallerNotFaultctl;
}

std::vector<std::string> rogueArgs(std::int32_t handSimPid) {
    return {kRogueProgram, std::to_string(handSimPid), control::kRogueName};
}

std::string rogueOutputFile(const Config& c, int number) {
    return auditRun(c) ? c.prefix + ".rogue." + std::to_string(number) : std::string();
}

Cred credFor(Role role) {
    if (role == Role::Classifier) return {true, kClassifierUid, kClassifierGid};
    return {};
}

std::vector<std::string> ownedRecordFiles(const Config& c, Role role, int number) {
    if (role != Role::Classifier || !auditRun(c)) return {};
    const std::string base = c.prefix + ".producer." + std::to_string(number);
    return {base + ".sent", base + ".windows"};
}

std::string schedProblem(const sched::Entry& e, int cpus, int minPriority, int maxPriority) {
    if (e.priority < minPriority || e.priority > maxPriority) {
        return "priority " + std::to_string(e.priority) + " is outside FIFO's " + std::to_string(minPriority) + ".." +
               std::to_string(maxPriority);
    }
    if (e.cpu == sched::kNotPinned) return "";
    if (e.cpu < 0 || e.cpu >= cpus || e.cpu >= 64) {
        return "CPU " + std::to_string(e.cpu) + " does not exist: this machine has " + std::to_string(cpus) + " (0.." +
               std::to_string(cpus - 1) + ")";
    }
    return "";
}

std::string schedText(const sched::Entry& e) {
    return "FIFO priority " + std::to_string(e.priority) +
           (e.cpu == sched::kNotPinned ? std::string(", not pinned") : ", CPU " + std::to_string(e.cpu));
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
                // Named as the source before /dev/emg is awaited: no read can complete a
                // window before the path exists.
                out.push_back(spawn(Role::Resmgr));
                out.push_back(authorize(Role::Resmgr));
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
            if (lc.phase == Phase::Up && lc.frozen && ev.nowMs >= lc.thawAtMs) {
                lc.frozen = false;
                out.push_back(onClassifier(ActionKind::Thaw));
            }
            if (lc.phase == Phase::Up && lc.rogueAlive && !lc.rogueKillSent && ev.nowMs >= lc.rogueKillAtMs) {
                lc.rogueKillSent = true;   // once; it stays alive for the launcher until collected
                out.push_back(plain(ActionKind::KillRogue));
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
                // supervisor's deadline covers the gap. A freeze ends with the classifier:
                // nothing is continued, the next classifier starts unfrozen.
                lc.frozen = false;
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
            } else if (ev.action == control::Action::KillClassifier) {
                out.push_back(onClassifier(ActionKind::Kill));
            } else if (ev.action == control::Action::CpuLoad) {
                lc.loadAlive = true;
                out.push_back(plain(ActionKind::SpawnLoad));
            } else if (ev.action == control::Action::Rogue) {
                lc.rogueAlive = true;
                lc.rogueKillSent = false;
                lc.rogueKillAtMs = ev.nowMs + control::kRogueBoundMs;
                Action rogue = plain(ActionKind::SpawnRogue);
                rogue.number = ++lc.rogues;
                out.push_back(rogue);
            } else if (control::sensorAction(ev.action)) {
                lc.sensorFaultUntilMs = ev.nowMs + control::kSensorFaultCountedMs;
                Action fault = plain(ActionKind::SensorFault);
                fault.role = Role::Resmgr;
                fault.number = static_cast<int>(control::sensorMode(ev.action));
                out.push_back(fault);
            } else {
                lc.frozen = true;
                lc.thawAtMs = ev.nowMs + cfg.freezeMs;
                out.push_back(onClassifier(ActionKind::Freeze));
            }
            break;
        }

        case EventKind::LoadGone:
            lc.loadAlive = false;
            break;

        case EventKind::RogueGone:
            lc.rogueAlive = false;
            break;

        case EventKind::StopRequest:
            lc.phase = Phase::Stopped;
            lc.respawnPending = false;
            lc.frozen = false;   // no continue: the stop is SIGKILL
            stopSenders(lc, out);
            out.push_back(plain(ActionKind::SendQuit));
            out.push_back(plain(ActionKind::ExitWithSupervisor));
            break;
    }
    return out;
}

std::string recordLine(const Recorded& r) {
    return std::string(program(r.role)) + " " + std::to_string(r.number) + " " + std::to_string(r.pid) + " " +
           std::to_string(r.startTime) + "\n";
}

std::string goneLine(std::int32_t pid) { return "gone " + std::to_string(pid) + "\n"; }

std::string orphanLabel(const Recorded& r) {
    std::string s = program(r.role);
    if (r.role == Role::Classifier) s += " " + std::to_string(r.number);
    return s;
}

Record parseRecord(const std::string& text) {
    Record rec;
    if (text.empty()) return rec;
    if (text.back() != '\n') return badRecord("the last line is not complete");
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = text.find('\n', at);
        lines.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    if (lines[0] != kRecordHeader) return badRecord("line 1 is not the header");
    if (lines.size() - 1 > kRecordMaxLines) return badRecord("more than " + std::to_string(kRecordMaxLines) + " lines");
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const std::string at = "line " + std::to_string(i + 1);
        const std::vector<std::string> f = fields(lines[i]);
        if (f.size() == 2 && f[0] == "gone") {
            std::int32_t pid = 0;
            if (!parsePid(f[1], pid)) return badRecord(at + ": not a pid");
            const auto it = std::find_if(rec.listed.begin(), rec.listed.end(), [pid](const Recorded& r) { return r.pid == pid; });
            if (it == rec.listed.end()) return badRecord(at + ": gone for a pid that is not listed");
            rec.listed.erase(it);
            continue;
        }
        Recorded r;
        std::uint64_t number = 0;
        if (f.size() != 4) return badRecord(at + ": not a record line");
        if (!parseRole(f[0], r.role)) return badRecord(at + ": not one of the four roles");
        if (!parseNumber(f[1], number) || number > 1000000 || (r.role == Role::Classifier) != (number != 0)) {
            return badRecord(at + ": the number does not fit the role");
        }
        r.number = static_cast<int>(number);
        if (!parsePid(f[2], r.pid)) return badRecord(at + ": not a pid");
        if (!parseNumber(f[3], r.startTime)) return badRecord(at + ": not a start time");
        for (const Recorded& other : rec.listed) {
            if (other.pid == r.pid) return badRecord(at + ": pid listed twice");
        }
        rec.listed.push_back(r);
    }
    return rec;
}

OrphanPlan orphanVerdict(const Record& recorded, const std::vector<Observed>& observed, std::int32_t self) {
    OrphanPlan plan;
    if (recorded.bad) {
        plan.badRecord = true;
        plan.why = recorded.why;
        return plan;
    }
    for (const Recorded& r : recorded.listed) {
        Orphan o;
        o.rec = r;
        o.verdict = OrphanVerdict::NotThatProcess;
        for (const Observed& seen : observed) {
            if (seen.pid != r.pid) continue;
            if (!seen.alive) o.verdict = OrphanVerdict::AlreadyGone;
            else if (seen.haveStartTime && seen.startTime == r.startTime && r.pid != self) o.verdict = OrphanVerdict::End;
            break;
        }
        plan.lines.push_back(o);
    }
    std::stable_sort(plan.lines.begin(), plan.lines.end(),
                     [](const Orphan& a, const Orphan& b) { return endRank(a.rec.role) < endRank(b.rec.role); });
    return plan;
}

}  // namespace steadyhand::launch
