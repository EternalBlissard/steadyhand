// Launcher policy: what the launcher does about each thing that happens to its children.
//
//   (state, event) -> (next state, actions)
//
// Decided here: the start order and when each sender is authorized, what a start step that
// does not complete leads to, which child is started again after it ends and when, what a
// stop request becomes, the verdict on every control request (restart, classifier kill,
// classifier freeze, sensor noise, sensor flatline, CPU load, rogue), when a frozen classifier is continued
// and when a rogue that has not ended is killed, the
// argument list of every child, the text of the record of started children (launcher -k) and
// what a later launcher does with each line of such a record (orphanVerdict), which row of
// the scheduling table (common/sched.h) each child is started with, whether this machine
// can apply a row at all (schedProblem), and which type of the security policy
// (qnx/image/secpol/steadyhand.secpol) each child is started under (typeFor).
// Not done here: spawning, message I/O, signals, waiting and the log (launcher/main.cpp).
//
// Rules this code keeps:
//   - only the four fixed programs are ever named, and only by role;
//   - a restart is sent to the supervisor only for an accepted restart request: the request
//     names the current run, that run is Failed by a status at most kControlStatusMaxAgeMs
//     old, and no restart was sent for that run id before;
//   - a kill goes only to the classifier this launcher spawned, and only when the request
//     names the current run and the newest classifier's number;
//   - a freeze (stop, then continue after cfg.freezeMs) goes only to that same classifier under
//     the same two conditions, one at a time; the continue is this code's own, on a Tick, and
//     is never sent for a classifier that has ended or after a stop request;
//   - a sensor fault is passed on to emg-resmgr only when the request names the current run
//     and no sensor fault this launcher passed on is still counted as running
//     (control::kSensorFaultCountedMs after it was accepted); its length is fixed here;
//   - the CPU load (cpu-load, not one of the four roles) is started only for an accepted
//     request that names the current run, one at a time: none while a load this launcher
//     started has not been collected. It gets a signal only in a stop (StopLoad);
//   - the rogue (rogue, not one of the four roles) is started only for an accepted request
//     that names the current run, one at a time: none while a rogue this launcher started has
//     not been collected. It gets SIGKILL once if it is still not collected
//     control::kRogueBoundMs after the request (KillRogue), and in a stop (StopRogue);
//   - only the classifier is started again. hand-sim, emg-resmgr and the supervisor are not;
//   - after a stop request nothing is started;
//   - a signal goes only to a pid this launcher spawned, with one more case: a pid that an
//     earlier launcher spawned and wrote into the record, when the process that has that pid
//     now has the start time the record gives. A pid whose process is gone, or is another
//     process (start time differs), or is this launcher itself, is left alone; a record that
//     is not well formed in every line ends nothing.
//
// Plain C++ with no operating-system calls, so it builds and is tested on the host
// (tests/launcher_test.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../common/messages.h"
#include "../common/sched.h"
#include "control.h"

namespace steadyhand::launch {

enum class Role : std::uint8_t { Supervisor, HandSim, Resmgr, Classifier };

const char* program(Role role);  // the file name under the bin directory

struct Config {
    std::string emgFile;             // -f
    std::string joins;               // -j, may be empty
    std::string prefix;              // -o; empty: demo run, no child gets a record option
    std::string telemetry;           // -t; handed to hand-sim as it is, may be empty
    std::uint64_t respawnMs = 300;   // -c: from the classifier's end to the next one's start
    std::uint64_t freezeMs = 1000;   // -z: from a freeze's stop to its continue
    std::uint64_t startTimeoutMs = 5000;  // for each start step
};

inline bool auditRun(const Config& c) { return !c.prefix.empty(); }

// Arguments of a child, program name first. `number` counts classifiers from 1 and is
// ignored for the other roles.
std::vector<std::string> childArgs(const Config& c, Role role, int number);

// The row of the scheduling table a child is started with (SCHED_FIFO, priority, CPU).
sched::Entry schedFor(Role role);

// The CPU load's program (under the bin directory, no arguments) and its row.
inline constexpr char kLoadProgram[] = "cpu-load";
inline sched::Entry loadSched() { return sched::kLoad; }

// The rogue's program (under the bin directory). It is started as a process of the
// classifier's kind: schedFor, typeFor and credFor of Role::Classifier. Its arguments are
// hand-sim's pid, as this launcher's spawn returned it, and control::kRogueName; `number`
// counts rogues from 1 and names its output file in an audit run ("" in a demo run).
inline constexpr char kRogueProgram[] = "rogue";
std::vector<std::string> rogueArgs(std::int32_t handSimPid);
std::string rogueOutputFile(const Config& c, int number);

// The type of the security policy (qnx/image/secpol/steadyhand.secpol, docs/security.md) a
// child is started under, the launcher's own, and the CPU load's. The names are the policy's:
// a name the loaded policy does not have is a failed spawn, never an untyped start.
const char* typeFor(Role role);
inline constexpr char kLauncherType[] = "sh_launcher_t";
inline constexpr char kLoadType[] = "sh_load_t";
// The type faultctl (faultctl/main.cpp) takes itself before it opens the launcher's name. The
// launcher looks its id up in the policy at its start and answers a control request only to a
// caller of that type (callerVerdict).
inline constexpr char kFaultctlType[] = "sh_faultctl_t";

// Who may ask: the verdict on the caller of a well-formed control request, given before
// verdict()'s rules and whatever the request says. `callerType` is the type id the kernel
// put into the message, `faultctlType` the id of kFaultctlType in the policy. None: go on to
// the request's own rules. Else CallerNotFaultctl: answered so, nothing done.
control::Reason callerVerdict(std::uint32_t callerType, std::uint32_t faultctlType);

// The user id and group id a child is started under, as a posix_spawn attribute beside its
// type and row. Only the classifier has one: the supervisor, hand-sim, emg-resmgr, the load
// and the launcher stay root. The number has no name in the guest (no /etc/passwd line).
// Credentials that cannot be set are a failed spawn, never a classifier started as root.
inline constexpr std::uint32_t kClassifierUid = 2001;
inline constexpr std::uint32_t kClassifierGid = 2001;
struct Cred {
    bool set = false;        // false: the child keeps the launcher's ids (root)
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
};
Cred credFor(Role role);

// The record files a child must be able to write under its own user id, and cannot create
// itself in a directory made by root: the classifier's two in an audit run, nothing else.
// The launcher creates them empty and gives them to credFor(role) just before the spawn.
std::vector<std::string> ownedRecordFiles(const Config& c, Role role, int number);

// Why a machine with `cpus` CPUs and SCHED_FIFO priorities minPriority..maxPriority cannot
// apply `e`; empty when it can. The launcher asks this for its own row and for every child's
// before it starts anything, and starts nothing on an answer: no fallback to inherited values.
std::string schedProblem(const sched::Entry& e, int cpus, int minPriority, int maxPriority);

// "FIFO priority 30, CPU 1" or "FIFO priority 8, not pinned": the launcher's lines.
std::string schedText(const sched::Entry& e);

// What the launcher waits for before the next start step.
enum class Await : std::uint8_t {
    None,
    SupervisorName,  // the supervisor's name can be opened
    RunRunning,      // the supervisor's status says Running
    EmgPath,         // /dev/emg exists
};

enum class EventKind : std::uint8_t {
    Begin,           // once, first
    StepDone,        // what the last Wait action named has happened
    Tick,            // time has passed; carries only `nowMs`
    ChildExited,     // role
    SpawnFailed,     // role: the Spawn action could not be carried out
    ControlRequest,  // action, runId, classifier and the status view
    StopRequest,
    LoadGone,        // the CPU load was collected, or could not be started
    RogueGone,       // the rogue was collected, or could not be started
};

// What the launcher knows of the supervisor's run when a control request arrives.
struct StatusView {
    bool haveStatus = false;
    std::uint64_t ageMs = 0;     // since the newest status reply
    std::uint32_t runId = 0;
    msg::Run run = msg::Run::WaitingForForce;
};

struct Event {
    EventKind kind = EventKind::Tick;
    std::uint64_t nowMs = 0;
    Role role = Role::Supervisor;
    // ControlRequest only.
    control::Action action = control::Action::Restart;
    std::uint32_t runId = 0;
    std::uint32_t classifier = 0;
    StatusView view;
};

enum class ActionKind : std::uint8_t {
    Spawn,           // role, number (classifier only)
    Authorize,       // role: HandSim as force source, Resmgr as source (of the windows it
                     // registers, source receipts), Classifier as producer; the pid is the
                     // one the launcher's own Spawn of that role returned
    Wait,            // await: report StepDone when it holds
    SendRestart,
    Stop,            // role: end that child if it runs
    SendQuit,        // ask the supervisor to write its logs and exit
    ExitWithSupervisor,  // wait for the supervisor and exit with its status
    Exit,            // exitCode
    Say,             // text: a line for the log, nothing else
    Reply,           // reason: answer the control request being handled; None means accepted.
                     // Always the first action of a ControlRequest's reaction.
    Kill,            // role (the classifier only): SIGKILL to the pid the launcher spawned.
                     // Its end is then seen like any other (ChildExited).
    Freeze,          // role (the classifier only): SIGSTOP to the pid the launcher spawned
    Thaw,            // role (the classifier only): SIGCONT to that same pid
    SensorFault,     // number: the mode (control::kSensorModeNoise or kSensorModeFlatline). One
                     // devctl to /dev/emg for control::kSensorFaultHops hops; emg-resmgr ends it.
    SpawnLoad,       // start cpu-load with sched::kLoad. Its end is reported as LoadGone.
    StopLoad,        // SIGKILL to the load this launcher started and collect it; only in a stop
    SpawnRogue,      // number: start rogue as a process of the classifier's kind. Its end is
                     // reported as RogueGone.
    KillRogue,       // SIGKILL to the rogue this launcher started: the bound has passed. Its end
                     // is then collected and reported like any other (RogueGone).
    StopRogue,       // SIGKILL to that rogue and collect it; only in a stop
};

struct Action {
    ActionKind kind = ActionKind::Say;
    Role role = Role::Supervisor;
    int number = 0;
    Await await = Await::None;
    int exitCode = 0;
    std::string text;
    control::Reason reason = control::Reason::None;
};

enum class Phase : std::uint8_t {
    Idle,
    AwaitName,     // supervisor spawned
    AwaitRunning,  // hand-sim spawned and authorized
    AwaitEmg,      // emg-resmgr spawned and authorized
    Up,            // first classifier spawned and authorized
    Stopped,       // stop request or a fatal end: nothing more is started
};

struct Lifecycle {
    Phase phase = Phase::Idle;
    std::uint64_t stepDeadlineMs = 0;  // meaningful in the three Await phases
    int classifiers = 0;               // classifiers started so far; the newest has this number
    bool respawnPending = false;
    std::uint64_t respawnAtMs = 0;
    bool frozen = false;               // the newest classifier was stopped and not yet continued
    std::uint64_t thawAtMs = 0;
    std::uint64_t sensorFaultUntilMs = 0;  // a sensor fault counts as running before this time; 0: none yet
    bool loadAlive = false;            // a CPU load was started and LoadGone has not come
    bool rogueAlive = false;           // a rogue was started and RogueGone has not come
    bool rogueKillSent = false;        // KillRogue was given for it
    std::uint64_t rogueKillAtMs = 0;   // when KillRogue is due for it
    int rogues = 0;                    // rogues started so far
    bool restartSent = false;          // a restart was sent for run id restartSentFor
    std::uint32_t restartSentFor = 0;
};

// Advances `lc` in place and returns what main must do, in order.
std::vector<Action> handle(Lifecycle& lc, const Config& cfg, const Event& ev);

// ---- The record of started children (launcher -k) ---------------------------------------
//
// A text file. First line kRecordHeader. Then, in the order things happened:
//
//   <role> <number> <pid> <start time>    a child was started. Role: the program's name;
//                                         number: the classifier's, 0 for the others; start
//                                         time: the kernel's for that process, nanoseconds.
//   gone <pid>                            the launcher collected that child.
//
// Unsigned decimals, one space between fields, every line ended by a newline. A file of no
// bytes at all is a record that lists nothing: it is what an emptied record looks like for
// the moment before its header is written again.
inline constexpr char kRecordHeader[] = "steadyhand-children 1";
inline constexpr std::size_t kRecordMaxLines = 64;   // after the header; more: not a record

struct Recorded {
    Role role = Role::Supervisor;
    int number = 0;
    std::int32_t pid = 0;
    std::uint64_t startTime = 0;
};

std::string recordLine(const Recorded& r);   // with the newline
std::string goneLine(std::int32_t pid);      // with the newline
std::string orphanLabel(const Recorded& r);  // "supervisor", "classifier 2"

struct Record {
    bool bad = false;
    std::string why;                // for the log, when bad
    std::vector<Recorded> listed;   // started and not cancelled by a `gone` line, in file order
};

// Bad: the header is not kRecordHeader, a line is not one of the two forms, the last line has
// no newline, a role is not one of the four, a number does not fit its role, a pid is below 2,
// a pid is listed twice at once, a `gone` names a pid that is not listed, or there are more
// than kRecordMaxLines lines. A bad record lists nothing.
Record parseRecord(const std::string& text);

// What the kernel says now about one recorded pid.
struct Observed {
    std::int32_t pid = 0;
    bool alive = false;
    bool haveStartTime = false;     // alive, and the start time could be read
    std::uint64_t startTime = 0;
};

enum class OrphanVerdict : std::uint8_t {
    End,             // alive with the recorded start time: it is the recorded process
    AlreadyGone,     // no such process
    NotThatProcess,  // alive, but not shown to be the recorded process: left alone
};

struct Orphan {
    Recorded rec;
    OrphanVerdict verdict = OrphanVerdict::NotThatProcess;
};

struct OrphanPlan {
    bool badRecord = false;         // then `lines` is empty: nothing is ended
    std::string why;
    std::vector<Orphan> lines;      // classifiers, emg-resmgr, hand-sim, supervisor: senders
                                    // first, the supervisor last
};

// End only for a listed pid whose observation says alive with the recorded start time. A pid
// with no observation, with an unreadable start time, or equal to `self` (the launcher that
// asks) is NotThatProcess.
OrphanPlan orphanVerdict(const Record& recorded, const std::vector<Observed>& observed, std::int32_t self);

}  // namespace steadyhand::launch
