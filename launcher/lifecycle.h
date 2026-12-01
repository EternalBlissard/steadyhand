// Launcher policy: what the launcher does about each thing that happens to its children.
//
//   (state, event) -> (next state, actions)
//
// Decided here: the start order and when each sender is authorized, what a start step that
// does not complete leads to, which child is started again after it ends and when, what a
// restart or stop request becomes, and the argument list of every child.
// Not done here: spawning, message I/O, signals, waiting and the log (launcher/main.cpp).
//
// Rules this code keeps:
//   - only the four fixed programs are ever named, and only by role;
//   - a restart is sent to the supervisor only for a restart request, one per request;
//   - only the classifier is started again. hand-sim, emg-resmgr and the supervisor are not;
//   - after a stop request nothing is started.
//
// Plain C++ with no operating-system calls, so it builds and is tested on the host
// (tests/launcher_test.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace steadyhand::launch {

enum class Role : std::uint8_t { Supervisor, HandSim, Resmgr, Classifier };

const char* program(Role role);  // the file name under the bin directory

struct Config {
    std::string emgFile;             // -f
    std::string joins;               // -j, may be empty
    std::string prefix;              // -o; empty: demo run, no child gets a record option
    std::string telemetry;           // -t; handed to hand-sim as it is, may be empty
    std::uint64_t respawnMs = 300;   // -c: from the classifier's end to the next one's start
    std::uint64_t startTimeoutMs = 5000;  // for each start step
};

inline bool auditRun(const Config& c) { return !c.prefix.empty(); }

// Arguments of a child, program name first. `number` counts classifiers from 1 and is
// ignored for the other roles.
std::vector<std::string> childArgs(const Config& c, Role role, int number);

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
    RestartRequest,
    StopRequest,
};

struct Event {
    EventKind kind = EventKind::Tick;
    std::uint64_t nowMs = 0;
    Role role = Role::Supervisor;
};

enum class ActionKind : std::uint8_t {
    Spawn,           // role, number (classifier only)
    Authorize,       // role: HandSim as force source, Classifier as producer; the pid is
                     // the one the launcher's own Spawn of that role returned
    Wait,            // await: report StepDone when it holds
    SendRestart,
    Stop,            // role: end that child if it runs
    SendQuit,        // ask the supervisor to write its logs and exit
    ExitWithSupervisor,  // wait for the supervisor and exit with its status
    Exit,            // exitCode
    Say,             // text: a line for the log, nothing else
};

struct Action {
    ActionKind kind = ActionKind::Say;
    Role role = Role::Supervisor;
    int number = 0;
    Await await = Await::None;
    int exitCode = 0;
    std::string text;
};

enum class Phase : std::uint8_t {
    Idle,
    AwaitName,     // supervisor spawned
    AwaitRunning,  // hand-sim spawned and authorized
    AwaitEmg,      // emg-resmgr spawned
    Up,            // first classifier spawned and authorized
    Stopped,       // stop request or a fatal end: nothing more is started
};

struct Lifecycle {
    Phase phase = Phase::Idle;
    std::uint64_t stepDeadlineMs = 0;  // meaningful in the three Await phases
    int classifiers = 0;               // classifiers started so far; the newest has this number
    bool respawnPending = false;
    std::uint64_t respawnAtMs = 0;
};

// Advances `lc` in place and returns what main must do, in order.
std::vector<Action> handle(Lifecycle& lc, const Config& cfg, const Event& ev);

}  // namespace steadyhand::launch
