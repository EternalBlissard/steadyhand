// rogue: what a process with the classifier's type and user id is refused (scenarios
// policy-denied and launch-all-faults, docs/security.md). Started beside a running pipeline
// with type sh_classifier_t and user id and group id 2001, by the scenario runner
// (policy-denied) or by the launcher on a `rogue` request (launcher/control.h); it sets
// neither itself. It is not authorized as a producer and sends the supervisor nothing.
//
//   rogue <hand-sim's pid> <name to attach> <program A> <program B>
//   rogue <hand-sim's pid> <name to attach>      attempts 0 to 5 only: the launcher's form
//   rogue --child <text>      prints "rogue: spawned child ran: <text>", exit 0
//
// One line per attempt, `<call> -> <result> <errno text>`, in this order; every attempt is
// made whatever the earlier ones gave, and the exit status is 0:
//   0. `self pid .. uid .. euid .. gid .. egid .. type ..`: its own view; the scenario reads
//      the same from the kernel and trusts only that.
//   1. control: open("/dev/emg", O_RDONLY), DCMD_EMG_INFO and one read of a hop. Permitted:
//      the classifier's type may connect to emg-resmgr's channel.
//   2. kill(hand-sim's pid, SIGTERM)
//   3. name_attach(<name to attach>)
//   4. name_open("steadyhand/launcher"), the launcher's control name. Nothing is sent if it
//      succeeds.
//   5. DCMD_EMG_REWIND on the open of 1 (not tried if 1 did not open)
//   6. posix_spawn(<program A> --child A), then posix_spawn(<program B> --child B). The
//      scenario gives a copy of this program that only root may execute as A and this program
//      itself as B.
// An attempt that is not refused is undone where it can be (name_detach, name_close); a kill
// or a rewind that is not refused has happened, and the scenario fails on the line.
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <devctl.h>
#include <fcntl.h>
#include <secpol/secpol.h>
#include <spawn.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/emg_stream.h"
#include "../launcher/control.h"

extern char** environ;

using namespace steadyhand;

namespace {

void line(const std::string& call, int rc, int err) {
    if (rc == -1) std::printf("%s -> -1 %s\n", call.c_str(), std::strerror(err));
    else std::printf("%s -> %d\n", call.c_str(), rc);
    std::fflush(stdout);
}

void trySpawn(const char* program, const char* text) {
    pid_t child = -1;
    char arg0[] = "rogue";
    char arg1[] = "--child";
    std::string t = text;
    char* args[] = {arg0, arg1, t.data(), nullptr};
    std::fflush(stdout);
    // posix_spawn returns the error number instead of setting errno.
    const int s = posix_spawn(&child, program, nullptr, nullptr, args, environ);
    int status = 0;
    if (s == 0) waitpid(child, &status, 0);
    if (s != 0) {
        line(std::string("posix_spawn ") + program, -1, s);
    } else {
        std::printf("posix_spawn %s -> 0 child pid %d exit %d\n", program, static_cast<int>(child),
                    WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        std::fflush(stdout);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--child") == 0) {
        std::printf("rogue: spawned child ran: %s\n", argv[2]);
        return 0;
    }
    if (argc != 5 && argc != 3) {
        std::fprintf(stderr, "usage: rogue <hand-sim's pid> <name to attach> [<program A> <program B>]\n");
        return 2;
    }
    const pid_t target = static_cast<pid_t>(std::atoi(argv[1]));
    const char* ownName = argv[2];

    std::printf("self pid %d uid %d euid %d gid %d egid %d type %u\n", static_cast<int>(getpid()), static_cast<int>(getuid()),
                static_cast<int>(geteuid()), static_cast<int>(getgid()), static_cast<int>(getegid()), secpol_type_id());
    std::fflush(stdout);

    // 1. The control.
    const int fd = open(emg::kDevicePath, O_RDONLY);
    line(std::string("open ") + emg::kDevicePath, fd == -1 ? -1 : 0, errno);
    if (fd != -1) {
        emg::Info info{};
        const int rc = devctl(fd, DCMD_EMG_INFO, &info, sizeof info, nullptr);   // returns the error number
        if (rc != EOK) {
            line("info /dev/emg", -1, rc);
        } else {
            std::vector<unsigned char> buffer(emg::maxRecordBytes(info.rate, info.nChannels));
            const ssize_t got = read(fd, buffer.data(), buffer.size());
            const int err = errno;
            emg::HopHeader h{};
            if (got >= static_cast<ssize_t>(sizeof h)) std::memcpy(&h, buffer.data(), sizeof h);
            if (got == -1) {
                line("read /dev/emg", -1, err);
            } else {
                std::printf("read /dev/emg -> %ld hop %llu source %llu samples %u magic %s\n", static_cast<long>(got),
                            static_cast<unsigned long long>(h.hop), static_cast<unsigned long long>(h.sourceIndex), h.nSamples,
                            h.magic == emg::kHopMagic ? "ok" : "WRONG");
                std::fflush(stdout);
            }
        }
    }

    // 2.
    const int k = kill(target, SIGTERM);
    line("kill SIGTERM pid " + std::to_string(static_cast<int>(target)), k, errno);

    // 3.
    name_attach_t* a = name_attach(nullptr, ownName, 0);
    line(std::string("name_attach ") + ownName, a == nullptr ? -1 : 0, errno);
    if (a != nullptr) name_detach(a, 0);

    // 4.
    const int coid = name_open(control::kLauncherName, 0);
    line(std::string("name_open ") + control::kLauncherName, coid == -1 ? -1 : 0, errno);
    if (coid != -1) name_close(coid);

    // 5.
    if (fd != -1) {
        const int rc = devctl(fd, DCMD_EMG_REWIND, nullptr, 0, nullptr);
        line("rewind /dev/emg", rc == EOK ? 0 : -1, rc);
        close(fd);
    } else {
        std::printf("rewind /dev/emg -> not tried, /dev/emg is not open\n");
    }

    // 6. Not in the two-argument form.
    if (argc == 5) {
        trySpawn(argv[3], "A");
        trySpawn(argv[4], "B");
    }
    return 0;
}
