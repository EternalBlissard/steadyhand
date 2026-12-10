// secpol_target: the passive half of the T5h toy-policy probe (docs/qnx-feature-check.md,
// row "Security policy pushed into the running guest"). Not part of the pipeline or of any
// scenario; started by hand in the guest, typed (`on -S /tmp/toy.bin -T toy_target_t`) or not.
//
//   secpol_target [name]          (default name: toy_target)
//
// Prints one line `self pid <n> uid <u> type <id>`, then tries name_attach(<name>) and prints
// `name_attach <name> -> 0` or `-> -1 <errno text>`. Counts SIGUSR1. Each message received on
// the name gets the count as its reply, so the actor can see whether its kill arrived. Ends on
// SIGTERM, or by SIGALRM after 120 s so a forgotten probe does not stay in the guest.
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <secpol/secpol.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <unistd.h>

namespace {

volatile std::sig_atomic_t gUsr1 = 0;

void onUsr1(int) { gUsr1 = gUsr1 + 1; }

union Incoming {
    std::uint16_t type;
    _pulse pulse;
    std::uint32_t probe;
    char raw[64];
};

}  // namespace

int main(int argc, char** argv) {
    const char* name = argc > 1 ? argv[1] : "toy_target";
    struct sigaction sa{};
    sa.sa_handler = onUsr1;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, nullptr);
    alarm(120);

    std::printf("self pid %d uid %d type %u\n", static_cast<int>(getpid()), static_cast<int>(getuid()),
                secpol_type_id());
    name_attach_t* attach = name_attach(nullptr, name, 0);
    if (attach == nullptr) {
        std::printf("name_attach %s -> -1 %s\n", name, std::strerror(errno));
        std::fflush(stdout);
        for (;;) pause();  // still a pid to signal
    }
    std::printf("name_attach %s -> 0\n", name);
    std::fflush(stdout);

    for (;;) {
        Incoming in;
        const rcvid_t rcvid = MsgReceive(attach->chid, &in, sizeof in, nullptr);
        if (rcvid == -1) {
            if (errno == EINTR) {
                std::printf("SIGUSR1 count %d\n", static_cast<int>(gUsr1));
                std::fflush(stdout);
                continue;
            }
            std::printf("MsgReceive -> -1 %s\n", std::strerror(errno));
            return 1;
        }
        if (rcvid == 0) {
            if (in.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(in.pulse.scoid);
            continue;
        }
        if (in.type == _IO_CONNECT) {  // name_open
            MsgReply(rcvid, EOK, nullptr, 0);
            continue;
        }
        const std::uint32_t count = static_cast<std::uint32_t>(gUsr1);
        MsgReply(rcvid, EOK, &count, sizeof count);
    }
}
