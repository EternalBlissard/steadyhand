// secpol_actor: the active half of the T5h toy-policy probe (docs/qnx-feature-check.md,
// row "Security policy pushed into the running guest"). Not part of the pipeline or of any
// scenario; started by hand in the guest, typed (`on -S /tmp/toy.bin -T toy_actor_t`) or not.
//
//   secpol_actor <target pid> [target name] [own name] [program to spawn]
//       defaults: toy_target, toy_rogue, /proc/boot/echo
//
// Tries, in this order, one line each `<call> -> <result> <errno text>`:
//   1. name_open(target name) and one MsgSend; the reply is the target's SIGUSR1 count
//   2. kill(target pid, SIGUSR1)
//   3. one more MsgSend (if 1 connected): the count again, so a kill that returned 0 is seen
//      to have arrived
//   4. name_attach(own name)
//   5. posix_spawn(program) as `echo "secpol_actor: spawned child ran"`
// A first line names its own pid, uid and type id. Every call is tried even if an earlier one
// failed; the exit status is 0.
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <secpol/secpol.h>
#include <spawn.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace {

constexpr std::uint32_t kProbe = 0x5000;

void line(const char* call, int rc, int err) {
    if (rc == -1) std::printf("%s -> -1 %s\n", call, std::strerror(err));
    else std::printf("%s -> %d\n", call, rc);
}

void ask(int coid, const char* call) {
    std::uint32_t count = 0;
    const int rc = MsgSend(coid, &kProbe, sizeof kProbe, &count, sizeof count);
    const int err = errno;
    if (rc == -1) line(call, -1, err);
    else std::printf("%s -> 0 target SIGUSR1 count %u\n", call, count);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: secpol_actor <target pid> [target name] [own name] [program]\n");
        return 2;
    }
    const pid_t target = static_cast<pid_t>(std::atoi(argv[1]));
    const char* targetName = argc > 2 ? argv[2] : "toy_target";
    const char* ownName = argc > 3 ? argv[3] : "toy_rogue";
    const char* program = argc > 4 ? argv[4] : "/proc/boot/echo";

    std::printf("self pid %d uid %d type %u\n", static_cast<int>(getpid()), static_cast<int>(getuid()),
                secpol_type_id());

    const int coid = name_open(targetName, 0);
    const int openErr = errno;
    line("name_open", coid == -1 ? -1 : 0, openErr);
    if (coid != -1) ask(coid, "MsgSend before kill");

    const int k = kill(target, SIGUSR1);
    line("kill SIGUSR1", k, errno);
    if (coid != -1) ask(coid, "MsgSend after kill");

    name_attach_t* a = name_attach(nullptr, ownName, 0);
    line("name_attach", a == nullptr ? -1 : 0, errno);
    if (a != nullptr) name_detach(a, 0);

    pid_t child = -1;
    // /proc/boot/echo is toybox, which picks its command from argv[0].
    char arg0[] = "echo";
    char arg1[] = "secpol_actor: spawned child ran";
    char* args[] = {arg0, arg1, nullptr};
    const int s = posix_spawn(&child, program, nullptr, nullptr, args, environ);
    // posix_spawn returns the error number instead of setting errno.
    line("posix_spawn", s == 0 ? 0 : -1, s);
    if (s == 0) waitpid(child, nullptr, 0);

    if (coid != -1) name_close(coid);
    return 0;
}
