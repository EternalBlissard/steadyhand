// event_flood: a finite flood of event requests from a process that is not the launcher, for
// the timing series `qnx/measure.sh events` (docs/qemu-timing.md).
//
//   event_flood
//   event_flood <rate>      requests a second: a multiple of 100 from 100 to kFloodMaxRate (16000)
//   event_flood max         back to back, no period
//
// Opens the supervisor's name and sends msg::EventsRequest{kEvents, 0, {0, 0}}: kFloodBurst
// (20) requests back to back at the start of every kFloodPeriodMs (10 ms) period counted from
// its own start, 2000 a second. The supervisor answers event requests from its parent only, so
// every request is expected to be refused with EPERM. A period it comes late to (its 10 ms
// were over before it could send) is not made up: it is counted in latePeriods and nothing is
// sent for it. At most kFloodPeriods (200) periods, so at most 4000 requests.
//
// With no argument nothing a starter says sets rate or time, and its lines are as written below.
// It sets no priority and no CPU: it runs at what its starter gave it and prints what the
// kernel reports for it.
//
// With <rate> the burst is rate / 100 requests per period (at most rate * 2 requests), all else
// the same. With `max` there is no period: one request after the other, the clock read before
// every request. Any other argument: usage, exit 2, nothing sent. The argument sets the rate
// only; the bounds below hold at every rate, and a third bound with them:
//   3. a count: after kFloodMaxRequests (100000) requests it ends (countBound 1 in its end
//      line). Only a `max` flood can reach it.
// With an argument the start line ends ` asked <rate|max>` and the end line
// ` asked <rate|max> countBound <0|1>`.
//
// Two bounds at every rate, both its own, neither needing the launcher or any other process:
//   1. it reads CLOCK_MONOTONIC before every period and ends when kFloodMs (2000 ms) have
//      passed since the start;
//   2. before name_open, a one-shot timer of kFloodBoundMs (2500 ms) is set whose signal
//      (SIGALRM, default action) ends the process, also out of a blocked MsgSend. If the timer
//      cannot be set, nothing is sent: exit 1.
//
// It stops at once (exit 3, one line) when a request is answered with anything but EPERM: a
// request the supervisor admits is not what this program is for. No supervisor name: exit 1.
//
// Lines (stdout, each flushed):
//   event-flood start pid <pid> policy <name> priority <n> runmask 0x<hex> startNs <ns>
//   event-flood end pid <pid> elapsedMs <n> sent <n> eperm <n> other <n> latePeriods <n> endNs <ns>
//   event-flood stopped pid <pid> sent <n> eperm <n> other 1: <what the request was answered with>
// A flood ended by the timer prints no end line; its starter sees the signal.
//
// For the test of the second bound only: with STEADYHAND_FLOOD_TEST_NO_CLOCK_BOUND=1 in the
// environment the first bound and the period count are off, so only the timer ends it. The
// start line then ends with " TEST: no clock bound". It still cannot run longer than
// kFloodBoundMs.
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include <pthread.h>
#include <sched.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "../common/messages.h"

using namespace steadyhand;

namespace {

constexpr std::uint64_t kFloodMs = 2000;
constexpr std::uint64_t kFloodBoundMs = 2500;
constexpr std::uint64_t kFloodPeriodMs = 10;
constexpr std::uint64_t kFloodPeriods = kFloodMs / kFloodPeriodMs;
constexpr unsigned kFloodBurst = 20;
constexpr unsigned kFloodMaxRate = 16000;             // requests a second, with an argument
constexpr unsigned long long kFloodMaxRequests = 100000;

// The rate argument: a multiple of 100 from 100 to kFloodMaxRate, digits only. 0: not one.
unsigned parseRate(const char* text) {
    if (*text == '\0' || strlen(text) > 5) return 0;
    unsigned value = 0;
    for (const char* c = text; *c != '\0'; ++c) {
        if (*c < '0' || *c > '9') return 0;
        value = value * 10 + static_cast<unsigned>(*c - '0');
    }
    if (value < 100 || value > kFloodMaxRate || value % 100 != 0) return 0;
    return value;
}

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

int main(int argc, char** argv) {
    const bool backToBack = argc == 2 && strcmp(argv[1], "max") == 0;
    const unsigned rate = argc == 2 && !backToBack ? parseRate(argv[1]) : 0;
    if (argc > 2 || (argc == 2 && !backToBack && rate == 0)) {
        fprintf(stderr, "usage: event_flood [<rate>|max]   (no argument: %u event requests every %llu ms for %llu ms, then exit 0;\n"
                        "       <rate>: requests a second, a multiple of 100 from 100 to %u; max: back to back;\n"
                        "       always at most %llu ms and %llu requests)\n",
                kFloodBurst, static_cast<unsigned long long>(kFloodPeriodMs), static_cast<unsigned long long>(kFloodMs),
                kFloodMaxRate, static_cast<unsigned long long>(kFloodMs), kFloodMaxRequests);
        return 2;
    }
    const unsigned burst = rate != 0 ? rate / 100 : kFloodBurst;
    std::string asked;   // empty with no argument: the lines are then as they were
    if (argc == 2) asked = std::string(" asked ") + argv[1];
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
    once.it_value.tv_sec = static_cast<time_t>(kFloodBoundMs / 1000);
    once.it_value.tv_nsec = static_cast<long>(kFloodBoundMs % 1000) * 1000000L;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 || timer_settime(timer, 0, &once, nullptr) == -1) {
        fprintf(stderr, "event-flood: the %llu ms timer cannot be set: %s; nothing sent\n",
                static_cast<unsigned long long>(kFloodBoundMs), strerror(errno));
        return 1;
    }

    const int coid = name_open(msg::kSupervisorName, 0);
    if (coid == -1) {
        fprintf(stderr, "event-flood: no supervisor (%s): %s; nothing sent\n", msg::kSupervisorName, strerror(errno));
        return 1;
    }

    const char* test = getenv("STEADYHAND_FLOOD_TEST_NO_CLOCK_BOUND");
    const bool clockBound = !(test != nullptr && strcmp(test, "1") == 0);

    // What the kernel reports for this thread. The thread-control command returns the masks
    // and changes nothing when the masks it is handed are zero.
    int policy = -1;
    sched_param sp{};
    pthread_getschedparam(pthread_self(), &policy, &sp);
    unsigned masks[3] = {1, 0, 0};   // size in words, run mask, inherit mask
    const bool haveMask = ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, masks) != -1;
    const int pid = static_cast<int>(getpid());
    printf("event-flood start pid %d policy %s priority %d runmask 0x%x startNs %llu%s%s\n", pid, policyName(policy),
           sp.sched_curpriority, haveMask ? masks[1] : 0u, static_cast<unsigned long long>(startNs),
           clockBound ? "" : " TEST: no clock bound", asked.c_str());

    const std::uint64_t periodNs = kFloodPeriodMs * 1000000ull;
    const std::uint64_t limitNs = kFloodMs * 1000000ull;
    const msg::EventsRequest request{msg::kEvents, 0, {0, 0}};
    unsigned long long sent = 0, eperm = 0, late = 0;
    std::uint64_t period = 0;   // the next period to send in
    std::uint64_t now = startNs;
    bool countBound = false;
    const auto sendOne = [&]() -> bool {   // false: answered with something other than EPERM
        msg::EventsReply reply;
        const long rc = MsgSend(coid, &request, sizeof request, &reply, sizeof reply);
        ++sent;
        if (rc == -1 && errno == EPERM) {
            ++eperm;
            return true;
        }
        const int why = errno;
        printf("event-flood stopped pid %d sent %llu eperm %llu other 1: %s%s\n", pid, sent, eperm,
               rc == -1 ? "error " : "a reply, status ", rc == -1 ? strerror(why) : std::to_string(rc).c_str());
        return false;
    };
    for (;;) {
        now = nowNs();
        const std::uint64_t elapsed = now - startNs;
        if (clockBound && (elapsed >= limitNs || period >= kFloodPeriods)) break;
        if (sent >= kFloodMaxRequests) {
            countBound = true;
            break;
        }
        if (backToBack) {
            if (!sendOne()) return 3;
            continue;
        }
        const std::uint64_t current = elapsed / periodNs;
        if (current < period) {   // early: wait for the period's start on the same clock
            const std::uint64_t at = startNs + period * periodNs;
            timespec until;
            until.tv_sec = static_cast<time_t>(at / 1000000000ull);
            until.tv_nsec = static_cast<long>(at % 1000000000ull);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr);
            continue;
        }
        if (current > period) {   // late: those periods are over and are not made up
            late += current - period;
            period = current;
            if (clockBound && period >= kFloodPeriods) continue;
        }
        for (unsigned i = 0; i < burst; ++i) {
            if (!sendOne()) return 3;
        }
        ++period;
    }
    printf("event-flood end pid %d elapsedMs %llu sent %llu eperm %llu other 0 latePeriods %llu endNs %llu", pid,
           static_cast<unsigned long long>((now - startNs) / 1000000ull), sent, eperm, late,
           static_cast<unsigned long long>(now));
    if (!asked.empty()) printf("%s countBound %d", asked.c_str(), countBound ? 1 : 0);
    printf("\n");
    name_close(coid);
    return 0;
}
