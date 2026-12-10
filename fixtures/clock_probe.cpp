// clock_probe: what the guest's CLOCK_MONOTONIC can resolve. A measuring tool for
// docs/qemu-timing.md (qnx/measure.sh runs it once, before a series, with no pipeline up).
//
//   clock_probe [-n <calls>] [-s <sleeps>]
//
// It makes itself SCHED_FIFO at hand-sim's priority on hand-sim's CPU (common/sched.h), then:
//   1. prints clock_getres(CLOCK_MONOTONIC) and the clock period the kernel reports
//      (ClockPeriod) and the cycle counter's rate from the system page;
//   2. reads the clock <calls> times back to back (default 1000000) and prints how many
//      steps between two readings were not zero, the smallest and the median of those, the
//      largest, and the mean cost of one call (whole loop divided by the calls);
//   3. sleeps <sleeps> times (default 1000) to an absolute 10 ms grid with clock_nanosleep
//      and prints, per sleep, how late the clock was when it returned: one line `L <ns>`.
// Everything is kept in memory and printed at the end; nothing is written to a file.
//
// Output lines are `<key> <value>`; tests/measure_report.py reads them. All values are
// guest times: on the QEMU guest they say what that guest's clock did, nothing about hardware.
#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <vector>

#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <unistd.h>

#include "../common/sched.h"

namespace {

std::uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

long count(const char* text, long lo, long hi) {
    char* end = nullptr;
    const long n = strtol(text, &end, 10);
    if (end == text || *end != '\0' || n < lo || n > hi) {
        fprintf(stderr, "clock_probe: a count must be between %ld and %ld\n", lo, hi);
        exit(2);
    }
    return n;
}

}  // namespace

int main(int argc, char** argv) {
    long calls = 1000000;
    long sleeps = 1000;
    for (int opt; (opt = getopt(argc, argv, "n:s:")) != -1;) {
        if (opt == 'n') calls = count(optarg, 2, 10000000);
        else if (opt == 's') sleeps = count(optarg, 1, 100000);
        else return 2;
    }

    const steadyhand::sched::Entry row = steadyhand::sched::kHandSim;
    sched_param sp{};
    sp.sched_priority = row.priority;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) {
        fprintf(stderr, "clock_probe: FIFO %d: %s\n", row.priority, strerror(errno));
        return 1;
    }
    unsigned mask = 1u << row.cpu;
    if (ThreadCtl(_NTO_TCTL_RUNMASK, reinterpret_cast<void*>(static_cast<std::uintptr_t>(mask))) == -1) {
        fprintf(stderr, "clock_probe: CPU %d: %s\n", row.cpu, strerror(errno));
        return 1;
    }
    printf("priority %d\ncpu %d\n", row.priority, row.cpu);

    timespec res{};
    clock_getres(CLOCK_MONOTONIC, &res);
    printf("getres_ns %lld\n", static_cast<long long>(res.tv_sec) * 1000000000ll + res.tv_nsec);
    _clockperiod period{};
    if (ClockPeriod(CLOCK_MONOTONIC, nullptr, &period, 0) == 0) printf("clock_period_ns %u\n", period.nsec);
    else printf("clock_period_ns unavailable (%s)\n", strerror(errno));
    printf("cycles_per_sec %" PRIu64 "\n", static_cast<std::uint64_t>(SYSPAGE_ENTRY(qtime)->cycles_per_sec));

    std::vector<std::uint64_t> stamps(static_cast<std::size_t>(calls));
    for (std::uint64_t& s : stamps) s = nowNs();
    std::vector<std::uint64_t> steps;
    steps.reserve(stamps.size());
    for (std::size_t i = 1; i < stamps.size(); ++i)
        if (stamps[i] != stamps[i - 1]) steps.push_back(stamps[i] - stamps[i - 1]);
    std::sort(steps.begin(), steps.end());
    printf("calls %ld\n", calls);
    printf("nonzero_steps %zu\n", steps.size());
    if (!steps.empty()) {
        printf("step_smallest_ns %" PRIu64 "\n", steps.front());
        printf("step_median_ns %" PRIu64 "\n", steps[(steps.size() - 1) / 2]);
        printf("step_largest_ns %" PRIu64 "\n", steps.back());
    }
    printf("call_cost_ns %.1f\n", static_cast<double>(stamps.back() - stamps.front()) / static_cast<double>(calls - 1));

    constexpr std::uint64_t kPeriodNs = 10000000ull;
    std::vector<std::int64_t> late(static_cast<std::size_t>(sleeps));
    std::uint64_t next = nowNs() + kPeriodNs;
    for (std::int64_t& l : late) {
        const timespec ts{static_cast<time_t>(next / 1000000000ull), static_cast<long>(next % 1000000000ull)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
        }
        l = static_cast<std::int64_t>(nowNs()) - static_cast<std::int64_t>(next);
        next += kPeriodNs;  // the grid is kept; a late return does not move it
    }
    printf("sleeps %ld\nsleep_period_ns %" PRIu64 "\n", sleeps, kPeriodNs);
    for (const std::int64_t l : late) printf("L %" PRId64 "\n", l);
    return 0;
}
