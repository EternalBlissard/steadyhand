// The launcher's control channel: one fixed-size request, one fixed-size reply.
//
// The launcher attaches kLauncherName (name_attach) and takes at most one request per pass of
// its loop. A request names an action, the run it is meant for and, for a classifier kill, the
// classifier's number. The launcher checks it against the supervisor's newest status and its
// own record (launcher/lifecycle.cpp), replies, and only then acts. A caller never names a
// program, a pid or a signal. faultctl (faultctl/main.cpp) is the client.
//
// KNOWN LIMIT until the security policy exists (task T5h): any process in the guest may open
// this name and send a request. The launcher does not check who the caller is; it only logs
// the caller's pid. What a caller can cause is bounded by the rules below: one restart of a
// run that has already Failed, and the end of the current classifier, which is started again.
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

enum class Action : std::uint16_t {
    Restart = 1,         // runId
    KillClassifier = 2,  // runId, classifier
};

inline bool knownAction(std::uint16_t a) { return a == 1 || a == 2; }

inline const char* actionName(Action a) {
    switch (a) {
        case Action::Restart: return "restart";
        case Action::KillClassifier: return "kill-classifier";
    }
    return "?";
}

struct Request {
    std::uint16_t type;        // kRequestType
    std::uint16_t action;      // Action
    std::uint32_t runId;       // the run the caller means
    std::uint32_t classifier;  // KillClassifier: the classifier's number; else 0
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
