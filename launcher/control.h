// The launcher's control channel: one fixed-size request, one fixed-size reply.
//
// The launcher attaches kLauncherName (name_attach) and takes at most one request per pass of
// its loop. A request names an action, the run it is meant for and, for a classifier kill or
// freeze, the classifier's number (a sensor fault, the CPU load and the rogue name the run only). The launcher checks it against the supervisor's newest
// status and its own record (launcher/lifecycle.cpp), replies, and only then acts. A caller
// never names a program, a pid, a signal, a duration, a seed or an amplitude. faultctl (faultctl/main.cpp) is the
// client.
//
// Freeze. The launcher stops the current classifier (SIGSTOP) and itself continues it (SIGCONT)
// after its own fixed time (launcher -z, default 1000 ms). There is no continue request, and
// the continue does not wait for any client. The classifier stays the same process: no new
// start, no new authorization. One freeze at a time. A freeze ends in one of four ways:
//   - the time is up: the launcher sends SIGCONT;
//   - the classifier ends while stopped (a kill request is still accepted then, and SIGKILL
//     ends a stopped process): no SIGCONT is sent, the next classifier is started as always;
//   - a stop request or a fatal end of the launcher's run: the classifier gets SIGKILL with
//     the other children, the continue is dropped;
//   - KNOWN LIMIT: the launcher itself is killed during a freeze. The classifier then stays
//     stopped until the next launcher started with -k ends it (SIGKILL, from the record of
//     started children). Nothing else continues or ends it.
//
// Sensor fault (noise, flatline). The launcher opens /dev/emg, sends emg-resmgr one devctl
// (DCMD_EMG_FAULT, common/emg_stream.h) that asks for kSensorFaultHops altered hops, and closes
// it; it never reads the stream. emg-resmgr ends the fault itself after that many hops, so a
// launcher that is killed, stopped or asked to stop leaves nothing to undo. The launcher counts
// its own fault as running for kSensorFaultCountedMs after it accepted the request and rejects
// another sensor fault in that time (`sensor fault active`): one at a time. The run's state, a
// freeze and a pending respawn are not rules: a sensor fault is accepted in a Failed run and
// while the classifier is stopped or absent. The outcome is the launcher's line after the
// request line: `sensor fault <mode>: hops A to B`, or `sensor fault <mode>: refused: <why>`
// (emg-resmgr gone, or busy with a fault some other process set). A refused one still counts
// as running for the same time. KNOWN LIMIT: the open of /dev/emg has no time limit of the
// launcher's own; an emg-resmgr that some other process has stopped would hold the launcher's
// loop there. Nothing in this pipeline stops emg-resmgr.
//
// CPU load (`flood`). The launcher starts the fixed program cpu-load (load/main.cpp) with the
// load's row of common/sched.h: above the classifier, on the classifier's CPU, below emg-resmgr,
// hand-sim and the supervisor. The program takes no argument: it spins for kLoadMs by its own
// reading of the clock and exits 0; a one-shot timer it sets at its start ends it at
// kLoadBoundMs if the loop has not. Both bounds are the load's own: the launcher sends it no
// signal while the pipeline runs and only collects it (`load ended: exit 0 after N ms`). One
// load of this launcher at a time (`load active` until the launcher has collected it). The
// run's state, a freeze, a pending respawn and a sensor fault are not rules. A stop request or
// a fatal end of the launcher's run ends a load that still runs with SIGKILL, with the other
// children. KNOWN LIMIT: the load is not written to the record of started children (-k). A
// launcher that is killed leaves its load running for what is left of the load's own time, at
// most kLoadBoundMs from the load's start; then it ends by itself. A launcher started in that
// time does not know of it and would accept another load.
//
// Rogue (`rogue`). The launcher starts the fixed program rogue (fixtures/rogue.cpp) as a process
// of the classifier's kind: the classifier's type (sh_classifier_t), the classifier's user id
// and group id, the classifier's row of common/sched.h. It is not authorized as a producer.
// Its two arguments are the launcher's own: the pid of the hand-sim this launcher spawned and
// the fixed name kRogueName. The program reads /dev/emg once (permitted) and then tries to
// signal hand-sim, attach that name, open the launcher's name and rewind /dev/emg, prints one
// line per attempt and exits 0. The launcher does not read or judge those lines: what refuses
// the attempts is the kernel (policy, user id) and emg-resmgr, not the launcher; the scenario
// (launch-all-faults) reads the lines. In an audit run they go to <prefix>.rogue.<n>, else to
// the launcher's output. The rogue ends by itself; if the launcher has not collected it
// kRogueBoundMs after the request, it sends SIGKILL, once, and collects it like any child. The
// outcome is one line: `rogue ended: exit 0 after N ms`, or `rogue ended: signal 9 after N ms`
// after the line that names the kill. One rogue at a time (`rogue active` until the launcher
// has collected it). The run's state, a freeze, a pending respawn, a sensor fault and a load
// are not rules. With no hand-sim running nothing is started (one line). A stop request or a
// fatal end of the launcher's run ends a rogue that still runs with SIGKILL, with the other
// children. KNOWN LIMIT: the rogue is not written to the record of started children (-k). A
// launcher that is killed leaves its rogue to end by itself; one that hangs (its read of
// /dev/emg waits for a hop that never comes) then stays until the guest is restarted, and a
// launcher started later does not know of it. KNOWN LIMIT: the pid given to the rogue is read
// when the request is accepted; nothing here guards against that pid being another process's
// by the time the rogue signals it. KNOWN LIMIT, seen by hand (QEMU guest): a rogue that
// waits for an emg-resmgr some other process has stopped is not ended by the bound's SIGKILL
// (the line `kill rogue ...: SIGKILL sent` comes at the bound, the end does not) and stays
// `rogue active`; it ended when emg-resmgr was ended, at the launcher's stop, which then took
// two of its 1000 ms collection limits longer. Nothing in this pipeline stops emg-resmgr.
//
// Who can open this name. Under the security policy (qnx/image/secpol/steadyhand.secpol) no
// pipeline type has a rule to connect to the launcher's channel: the kernel refuses the
// connect to a process of the classifier's type (scenario policy-denied: name_open fails,
// "Operation not permitted") and, by the same table but not tested, to hand-sim's, the
// supervisor's, emg-resmgr's and the load's.
// An untyped process (type `default`: the scenario harness, an ssh login) reaches every typed
// one without a rule, so the kernel lets it open this name too. The launcher therefore checks
// the caller itself: the kernel puts the sender's type id into every message, and a
// well-formed request is answered only when that id is the one of sh_faultctl_t
// (launch::kFaultctlType), looked up in the policy when the launcher starts. Any other type:
// `rejected: caller's type is not faultctl's` (Reason::CallerNotFaultctl), before any other
// rule, nothing done. Every request line names the caller's pid and type id. faultctl takes
// that type itself (faultctl/main.cpp); the policy gives the type the connect to this channel
// and nothing else of the pipeline.
// KNOWN LIMIT: the type keeps out the pipeline's own types and an untyped sender that does
// not take it; it does not keep out root. The policy lets every untyped process take
// sh_faultctl_t the way faultctl does (`default` holds settypeid for it), and any untyped
// process may start faultctl. An id is looked up once: a policy pushed while the launcher
// runs that numbers its types differently is not noticed.
// What a caller of faultctl's type can cause is bounded by the rules below: one restart of a
// run that has already Failed, the end of the current classifier, which is started again, and
// one freeze of the current classifier at a time, each of the launcher's fixed length (so a
// caller that asks again and again can keep the classifier stopped most of the time), and one
// sensor fault at a time of the fixed length below (asked again and again: altered samples
// for 2000 ms of every 2500 ms), and one CPU load at a time of the fixed length below (asked
// again and again: the classifier gets its CPU only between two loads), and one rogue at a
// time (asked again and again: one more reader of /dev/emg at the classifier's priority on the
// classifier's CPU, and one refused rewind in emg-resmgr's log, per request).
//
// A message of another size or type, or with an action not listed here, is rejected: one log
// line, nothing done.
//
// Plain C++ with no operating-system calls: also included by the host tests.
#pragma once

#include <cstdint>

namespace steadyhand::control {

inline constexpr char kLauncherName[] = "steadyhand/launcher";

// Outside the supervisor's types (common/messages.h, 0x53xx) and the system's (0x000..0x1ff).
inline constexpr std::uint16_t kRequestType = 0x5401;

// The supervisor's status the launcher judges a request by may be at most this old.
// Launcher-only, so it is not in common/params.toml.
inline constexpr std::uint64_t kControlStatusMaxAgeMs = 500;

// A sensor fault: its length in hops, the same for noise and flatline, and how long the
// launcher counts it as running: the hops at 50 ms each (emg::kHopMs) plus 500 ms.
// Launcher-only, so not in common/params.toml. launcher/main.cpp checks the three numbers
// below against common/emg_stream.h when it is compiled.
inline constexpr std::uint32_t kSensorFaultHops = 40;
inline constexpr std::uint64_t kSensorFaultHopMs = 50;
inline constexpr std::uint64_t kSensorFaultCountedMs = kSensorFaultHops * kSensorFaultHopMs + 500;
inline constexpr std::uint32_t kSensorModeNoise = 1;     // emg::kFaultNoise
inline constexpr std::uint32_t kSensorModeFlatline = 2;  // emg::kFaultFlatline

// The CPU load (load/main.cpp): how long its loop runs, and when its own timer ends it if the
// loop has not. Launcher-side numbers, so not in common/params.toml.
inline constexpr std::uint64_t kLoadMs = 2000;
inline constexpr std::uint64_t kLoadBoundMs = 2500;

// The rogue (fixtures/rogue.cpp): the name it tries to attach, and how long after the request
// the launcher ends it if it has not collected it. Launcher-side, so not in common/params.toml.
inline constexpr char kRogueName[] = "steadyhand/rogue-attempt";
inline constexpr std::uint64_t kRogueBoundMs = 1000;

enum class Action : std::uint16_t {
    Restart = 1,         // runId
    KillClassifier = 2,  // runId, classifier
    FreezeClassifier = 3,  // runId, classifier
    SensorNoise = 4,     // runId
    SensorFlatline = 5,  // runId
    CpuLoad = 6,         // runId; faultctl's word for it is `flood`
    Rogue = 7,           // runId
};

inline bool knownAction(std::uint16_t a) { return a >= 1 && a <= 7; }

inline bool sensorAction(Action a) { return a == Action::SensorNoise || a == Action::SensorFlatline; }

// The emg-resmgr fault mode of a sensor action; 0 for the others.
inline std::uint32_t sensorMode(Action a) {
    return a == Action::SensorNoise ? kSensorModeNoise : a == Action::SensorFlatline ? kSensorModeFlatline : 0;
}

inline const char* actionName(Action a) {
    switch (a) {
        case Action::Restart: return "restart";
        case Action::KillClassifier: return "kill-classifier";
        case Action::FreezeClassifier: return "freeze-classifier";
        case Action::SensorNoise: return "noise";
        case Action::SensorFlatline: return "flatline";
        case Action::CpuLoad: return "flood";
        case Action::Rogue: return "rogue";
    }
    return "?";
}

struct Request {
    std::uint16_t type;        // kRequestType
    std::uint16_t action;      // Action
    std::uint32_t runId;       // the run the caller means
    std::uint32_t classifier;  // KillClassifier, FreezeClassifier: the classifier's number; else 0
};

enum class Reason : std::uint16_t {
    None = 0,
    StartNotComplete = 1,
    NoFreshStatus = 2,
    NotCurrentRun = 3,
    RunNotFailed = 4,
    AlreadySent = 5,
    NotCurrentClassifier = 6,
    NoClassifier = 7,
    UnknownAction = 8,
    AlreadyFrozen = 9,
    SensorFaultActive = 10,
    LoadActive = 11,
    RogueActive = 12,
    CallerNotFaultctl = 13,
};

inline const char* reasonText(Reason r) {
    switch (r) {
        case Reason::None: return "";
        case Reason::StartNotComplete: return "start not complete";
        case Reason::NoFreshStatus: return "no fresh status";
        case Reason::NotCurrentRun: return "not the current run";
        case Reason::RunNotFailed: return "run not failed";
        case Reason::AlreadySent: return "already sent";
        case Reason::NotCurrentClassifier: return "not the current classifier";
        case Reason::NoClassifier: return "no classifier";
        case Reason::UnknownAction: return "unknown action";
        case Reason::AlreadyFrozen: return "already frozen";
        case Reason::SensorFaultActive: return "sensor fault active";
        case Reason::LoadActive: return "load active";
        case Reason::RogueActive: return "rogue active";
        case Reason::CallerNotFaultctl: return "caller's type is not faultctl's";
    }
    return "?";
}

struct Reply {
    std::uint16_t result;  // 1 accepted, 0 rejected
    std::uint16_t reason;  // Reason; None when accepted
};

static_assert(sizeof(Request) == 12, "control request layout");
static_assert(sizeof(Reply) == 4, "control reply layout");

}  // namespace steadyhand::control
