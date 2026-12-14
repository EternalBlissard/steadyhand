// cpu-load: a finite CPU load, for the classifier starvation experiment (docs/scheduling.md).
//
//   cpu-load
//
// One thread that spins for control::kLoadMs (2000 ms) and exits 0. No argument, no option:
// nothing a starter says sets the time. It sets no priority and no CPU either: it runs at what
// its starter gave it (the launcher: the load's row of common/sched.h, as spawn attributes) and
// prints what the kernel reports for it.
//
// Two bounds, both its own, neither needing any other process to run:
//   1. the loop reads CLOCK_MONOTONIC on every pass and ends when kLoadMs have passed since
//      the start;
//   2. before the loop, a one-shot timer of control::kLoadBoundMs (2500 ms) is set whose signal
//      (SIGALRM, default action) ends the process. If the timer cannot be set, nothing spins:
//      exit 1.
// The loop touches the clock and its own counter, nothing else: no message, file or device.
//
// Lines (stdout, each flushed):
//   cpu-load   start pid <pid> policy <name> priority <n> runmask 0x<hex> startNs <ns>
//   cpu-load   end pid <pid> elapsedMs <n> passes <n> endNs <ns>
// A load ended by the timer prints no end line; its starter sees the signal.
//
// For the test of the second bound only: with STEADYHAND_LOAD_TEST_NO_CLOCK_BOUND=1 in the
// environment the loop does not look at the elapsed time, so only the timer ends it (scenario
// load-alone). The start line then ends with " TEST: no clock bound". It still cannot run
// longer than kLoadBoundMs.
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "../launcher/control.h"

using namespace steadyhand;

namespace {

std::uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

const char* policyName(int policy) {
    switch (policy) {
        case SCHED_FIFO: return "FIFO";
        case SCHED_RR: return "RR";
        case SCHED_OTHER: return "OTHER";
        case SCHED_SPORADIC: return "SPORADIC";
    }
    return "?";
}

}  // namespace

int main(int argc, char**) {
    if (argc != 1) {
        fprintf(stderr, "usage: cpu-load   (no arguments: %llu ms, then exit 0)\n", static_cast<unsigned long long>(control::kLoadMs));
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::uint64_t startNs = nowNs();

    // The second bound first. SIGALRM at its default action and not blocked, whatever was inherited.
    signal(SIGALRM, SIG_DFL);
    sigset_t alarmOnly;
    sigemptyset(&alarmOnly);
    sigaddset(&alarmOnly, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &alarmOnly, nullptr);
    sigevent ev{};
    ev.sigev_notify = SIGEV_SIGNAL;
    ev.sigev_signo = SIGALRM;
    timer_t timer;
    itimerspec once{};
    once.it_value.tv_sec = static_cast<time_t>(control::kLoadBoundMs / 1000);
    once.it_value.tv_nsec = static_cast<long>(control::kLoadBoundMs % 1000) * 1000000L;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 || timer_settime(timer, 0, &once, nullptr) == -1) {
        fprintf(stderr, "cpu-load: the %llu ms timer cannot be set: %s; nothing done\n",
                static_cast<unsigned long long>(control::kLoadBoundMs), strerror(errno));
        return 1;
    }

    const char* test = getenv("STEADYHAND_LOAD_TEST_NO_CLOCK_BOUND");
    const bool clockBound = !(test != nullptr && strcmp(test, "1") == 0);

    // What the kernel reports for this thread. The thread-control command returns the masks
    // and changes nothing when the masks it is handed are zero.
    int policy = -1;
    sched_param sp{};
    pthread_getschedparam(pthread_self(), &policy, &sp);
    unsigned masks[3] = {1, 0, 0};   // size in words, run mask, inherit mask
    const bool haveMask = ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, masks) != -1;
    printf("cpu-load   start pid %d policy %s priority %d runmask 0x%x startNs %llu%s\n", static_cast<int>(getpid()),
           policyName(policy), sp.sched_curpriority, haveMask ? masks[1] : 0u, static_cast<unsigned long long>(startNs),
           clockBound ? "" : " TEST: no clock bound");

    const std::uint64_t limitNs = control::kLoadMs * 1000000ull;
    volatile std::uint64_t passes = 0;
    std::uint64_t now = startNs;
    for (;;) {
        now = nowNs();
        passes = passes + 1;
        if (clockBound && now - startNs >= limitNs) break;
    }
    printf("cpu-load   end pid %d elapsedMs %llu passes %llu endNs %llu\n", static_cast<int>(getpid()),
           static_cast<unsigned long long>((now - startNs) / 1000000ull), static_cast<unsigned long long>(passes),
           static_cast<unsigned long long>(now));
    return 0;
}
