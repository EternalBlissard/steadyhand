// faultctl: the client of the launcher's control channel (launcher/control.h).
//
//   faultctl restart <runId>
//   faultctl kill-classifier <runId> <classifier>
//   faultctl freeze-classifier <runId> <classifier>
//   faultctl noise <runId>
//   faultctl flatline <runId>
//   faultctl flood <runId>
//   faultctl rogue <runId>
//
// It sends one request to the launcher's name and prints the launcher's answer: "accepted", or
// "rejected: <reason>". The launcher decides; this program holds no authority of its own and
// names no program, pid, signal, duration, seed or amplitude: how long a freeze or a sensor fault lasts and what the
// noise is are the launcher's and emg-resmgr's; `flood` asks for the launcher's CPU load on
// the classifier's CPU, whose length, priority and CPU are fixed (launcher/control.h); `rogue`
// asks for the launcher's fixed rogue program, started with the classifier's type and user id,
// whose target pid and name are the launcher's (launcher/control.h). The action comes from the fixed table below, and a number
// is at most 10 decimal digits and fits 32 bits. Anything else: usage, exit 2.
//
// Security policy (qnx/image/secpol/steadyhand.secpol, docs/security.md). After its arguments
// are read and before it opens the launcher's name, this program takes the type
// launch::kFaultctlType (sh_faultctl_t) itself, as the launcher takes its own. The launcher
// answers a request only to a caller of that type (launcher/control.h). With no policy in
// force, or one that does not let this process take the type, it says so in one line and
// sends nothing: exit 3. The type may connect to the launcher's channel and to no other
// process of the pipeline.
//
// Exit status: 0 accepted, 1 rejected, 2 usage, 3 no policy or no type for faultctl, no
// launcher, or no answer within 1 s.
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <secpol/secpol.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "../launcher/control.h"
#include "../launcher/lifecycle.h"

using namespace steadyhand;

namespace {

constexpr std::uint64_t kAnswerLimitMs = 1000;

struct Entry {
    const char* name;
    control::Action action;
    int numbers;   // arguments after the name
};

const Entry kActions[] = {
    {"restart", control::Action::Restart, 1},
    {"kill-classifier", control::Action::KillClassifier, 2},
    {"freeze-classifier", control::Action::FreezeClassifier, 2},
    {"noise", control::Action::SensorNoise, 1},
    {"flatline", control::Action::SensorFlatline, 1},
    {"flood", control::Action::CpuLoad, 1},
    {"rogue", control::Action::Rogue, 1},
};

int usage() {
    fprintf(stderr, "usage: faultctl restart <runId>\n"
                    "       faultctl kill-classifier <runId> <classifier>\n"
                    "       faultctl freeze-classifier <runId> <classifier>\n"
                    "       faultctl noise <runId>\n"
                    "       faultctl flatline <runId>\n"
                    "       faultctl flood <runId>\n"
                    "       faultctl rogue <runId>\n");
    return 2;
}

// 1 to 10 decimal digits, at most 4294967295.
bool number(const char* text, std::uint32_t& out) {
    const std::size_t n = strlen(text);
    if (n == 0 || n > 10) return false;
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        v = v * 10 + static_cast<std::uint64_t>(text[i] - '0');
    }
    if (v > 0xffffffffull) return false;
    out = static_cast<std::uint32_t>(v);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const Entry* entry = nullptr;
    for (const Entry& e : kActions)
        if (strcmp(argv[1], e.name) == 0) entry = &e;
    if (entry == nullptr || argc != 2 + entry->numbers) return usage();

    control::Request request{control::kRequestType, static_cast<std::uint16_t>(entry->action), 0, 0};
    if (!number(argv[2], request.runId)) return usage();
    if (entry->numbers == 2 && !number(argv[3], request.classifier)) return usage();

    std::uint32_t policy = SECPOL_POLICY_ID_NO_POLICY;
    if (secpol_get_policy_id(&policy) != 0 || policy == SECPOL_POLICY_ID_NO_POLICY) {
        printf("no type: no security policy is in force in this guest: nothing sent\n");
        return 3;
    }
    if (secpol_transition_type(nullptr, launch::kFaultctlType, SECPOL_TYPE_NAME) != 0) {
        printf("no type: cannot take the type %s under policy id %u: %s: nothing sent\n", launch::kFaultctlType, policy,
               strerror(errno));
        return 3;
    }

    const int coid = name_open(control::kLauncherName, 0);
    if (coid == -1) {
        printf("no launcher: %s\n", strerror(errno));
        return 3;
    }
    sigevent unblock;
    SIGEV_UNBLOCK_INIT(&unblock);
    std::uint64_t limitNs = kAnswerLimitMs * 1000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, &unblock, &limitNs, nullptr);
    control::Reply reply{};
    if (MsgSend(coid, &request, sizeof request, &reply, sizeof reply) == -1) {
        printf("no answer: %s\n", strerror(errno));
        return 3;
    }
    if (reply.result == 1) {
        printf("accepted\n");
        return 0;
    }
    printf("rejected: %s\n", control::reasonText(static_cast<control::Reason>(reply.reason)));
    return 1;
}
