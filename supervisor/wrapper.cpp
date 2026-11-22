// Supervisor process: the QNX wrapper around the pure state machine in step.cpp.
//
//   supervisor [-o <output-prefix>]
//
// One thread, one channel, one receive loop. Inputs are handled one at a time in the
// order MsgReceive returns them, and that order is the order of the log.
//
// The wrapper owns everything the state machine has no notion of:
//   * who may send what (process identity comes from the kernel, never from the message)
//   * the 10 ms tick, delivered as a timer pulse
//   * the run lifecycle: no run without a fresh force reading; stale or invalid force
//     latches Failed until the launcher asks for a restart
// It never changes the state machine's state except by calling step().
//
// Outputs:
//   stdout                  one line per event, mode change or wrapper decision
//   <prefix>.trace          every step() input with the resulting state and output, in
//                           the format of lean/TraceGen.lean, so the host can replay it
//   <prefix>.times          one line per trace line: microseconds since start
// Records are kept in memory and written at exit, so logging never blocks the loop.
//
// Not done here yet: source receipts, the actuator rewarm after restart, kernel-trace
// evidence, security policy. Timer overruns are counted, not compensated.
#include <cerrno>
#include <cstdarg>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <pthread.h>
#include <sched.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

#include "../common/messages.h"
#include "../common/params.h"
#include "step.h"

using namespace steadyhand;
namespace p = steadyhand::params;

namespace {

constexpr int kSupervisorPriority = 40;
constexpr int kTickPulse = _PULSE_CODE_MINAVAIL + 1;
constexpr std::size_t kMaxRecords = 400000;

const char* const kModeNames[] = {"ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING"};
const char* const kEventNames[] = {"enteredHold",     "enteredRelax",   "holdTimeout",
                                   "recoveryStarted", "recoveryFailed", "recovered",
                                   "targetChanged",   "commandRejected", "sessionReplaced"};
const char* const kRunNames[] = {"WAITING_FOR_FORCE", "RUNNING", "FAILED"};
const char* const kFailNames[] = {"none",           "force stale",          "force sample order",
                                  "force timestamp in the future", "force out of range",
                                  "force message malformed"};

struct Record {
    bool reset;  // a new run starts here: the state machine was set to its initial state
    Input input;
    State state;
    Output output;
    std::uint64_t timeUs;
};

struct Session {
    pid_t pid = -1;      // set by the launcher
    int scoid = -1;      // bound at the first message from that pid
};

struct Supervisor {
    State state = initialState();
    msg::Run run = msg::Run::WaitingForForce;
    msg::FailReason failReason = msg::FailReason::None;
    std::uint32_t runId = 0;
    std::uint32_t generation = 0;
    Joints lastTargets{0, 0, 0, 0, 0};
    std::uint32_t lastForceLimit = 0;

    Session producer;
    Session forceSource;
    pid_t launcher = -1;

    bool haveForce = false;
    std::uint32_t lastSampleSeq = 0;
    std::uint64_t lastSampleNs = 0;

    std::uint32_t activations = 0;
    std::uint32_t unauthorized = 0;
    std::uint32_t commandsNoRun = 0;
    std::uint32_t maxForceAgeUs = 0;
    std::uint32_t receivePriority = 0;
    std::uint64_t timerOverruns = 0;

    std::uint64_t startNs = 0;
    std::vector<Record> records;
    bool recordsFull = false;
};

std::uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(ts.tv_nsec);
}

std::uint64_t sinceStartUs(const Supervisor& s) { return (nowNs() - s.startNs) / 1000; }

void say(const Supervisor& s, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void say(const Supervisor& s, const char* fmt, ...) {
    char text[200];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    const std::uint64_t us = sinceStartUs(s);
    printf("supervisor %6" PRIu64 ".%03" PRIu64 " ms  %s\n", us / 1000, us % 1000, text);
}

// The only place the state machine advances.
Output feed(Supervisor& s, const Input& input, bool reset = false) {
    const Mode before = s.state.mode;
    const StepResult r = step(s.state, input);
    s.state = r.state;
    s.lastTargets = r.output.joints;
    s.lastForceLimit = r.output.forceLimit;
    ++s.generation;

    if (s.records.size() < kMaxRecords) {
        s.records.push_back({reset, input, r.state, r.output, sinceStartUs(s)});
    } else {
        s.recordsFull = true;
    }

    if (r.output.event == Event::Recovered) ++s.activations;
    if (r.output.event != Event::None || before != r.state.mode) {
        say(s, "%-10s -> %-10s event=%s", kModeNames[static_cast<int>(before)],
            kModeNames[static_cast<int>(r.state.mode)],
            r.output.event == Event::None ? "-" : kEventNames[static_cast<int>(r.output.event)]);
    }
    return r.output;
}

void fail(Supervisor& s, msg::FailReason reason) {
    if (s.run != msg::Run::Running) return;
    s.run = msg::Run::Failed;
    s.failReason = reason;
    say(s, "RUN %u FAILED: %s. Commands disabled until restart.", s.runId,
        kFailNames[static_cast<int>(reason)]);
}

// Identity check. The pid and server connection id come from the kernel's message info.
// A session is the first connection the named process uses; a second connection from
// the same process is refused.
bool fromSession(Session& session, const _msg_info& info) {
    if (session.pid == -1 || info.pid != session.pid) return false;
    if (session.scoid == -1) session.scoid = info.scoid;
    return info.scoid == session.scoid;
}

void refuse(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const char* what) {
    ++s.unauthorized;
    say(s, "REFUSED %s from pid %d: not the authorized sender", what, static_cast<int>(info.pid));
    MsgError(rcvid, EPERM);
}

void onTick(Supervisor& s) {
    if (s.run != msg::Run::Running) return;
    const std::uint64_t now = nowNs();
    if (now - s.lastSampleNs > static_cast<std::uint64_t>(p::forceMaxAgeMs) * 1000000ull) {
        fail(s, msg::FailReason::ForceStale);
        return;
    }
    Input in{};
    in.kind = InputKind::Tick;
    feed(s, in);
}

void onCommand(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const msg::Command& m) {
    if (!fromSession(s.producer, info)) {
        refuse(s, rcvid, info, "command");
        return;
    }
    msg::CommandReply reply{};
    reply.runId = s.runId;
    if (s.run != msg::Run::Running) {
        ++s.commandsNoRun;
    } else {
        Input in{};
        if (static_cast<std::size_t>(info.srcmsglen) == sizeof m) {
            in.kind = InputKind::Command;
            in.seq = m.seq;
            in.gesture = m.gesture;
            in.confidence = m.confidence;
        } else {
            in.kind = InputKind::Rejected;  // authorized sender, unusable message
        }
        const Output out = feed(s, in);
        reply.reply = static_cast<std::uint16_t>(out.reply);
    }
    reply.run = s.run;
    reply.mode = static_cast<std::uint8_t>(s.state.mode);
    MsgReply(rcvid, EOK, &reply, sizeof reply);
}

void onForce(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const msg::Force& m) {
    if (!fromSession(s.forceSource, info)) {
        refuse(s, rcvid, info, "force sample");
        return;
    }
    const std::uint64_t now = nowNs();
    msg::FailReason bad = msg::FailReason::None;
    if (static_cast<std::size_t>(info.srcmsglen) != sizeof m) {
        bad = msg::FailReason::ForceMalformed;
    } else if (s.haveForce && m.sampleSeq <= s.lastSampleSeq) {
        bad = msg::FailReason::ForceOrder;
    } else if (m.timestampNs > now) {
        bad = msg::FailReason::ForceTimestamp;
    } else if (now - m.timestampNs > static_cast<std::uint64_t>(p::forceMaxAgeMs) * 1000000ull) {
        bad = msg::FailReason::ForceStale;
    } else if (m.value > p::forceSensorMax) {
        bad = msg::FailReason::ForceRange;
    }

    if (bad != msg::FailReason::None) {
        // An unusable sample never refreshes validity. During a run it ends the run;
        // before a run it simply does not start one.
        if (s.run == msg::Run::Running) fail(s, bad);
        else if (s.run == msg::Run::WaitingForForce)
            say(s, "force sample ignored: %s", kFailNames[static_cast<int>(bad)]);
    } else if (s.run != msg::Run::Failed) {
        s.haveForce = true;
        s.lastSampleSeq = m.sampleSeq;
        s.lastSampleNs = m.timestampNs;
        const auto ageUs = static_cast<std::uint32_t>((now - m.timestampNs) / 1000);
        bool reset = false;
        if (s.run == msg::Run::WaitingForForce) {
            s.run = msg::Run::Running;
            s.failReason = msg::FailReason::None;
            ++s.runId;
            s.generation = 0;
            s.activations = 0;
            s.maxForceAgeUs = 0;
            s.state = initialState();
            reset = true;
            say(s, "RUN %u started on a fresh force reading (value %u, age %u us)", s.runId,
                m.value, ageUs);
        }
        if (ageUs > s.maxForceAgeUs) s.maxForceAgeUs = ageUs;
        Input in{};
        in.kind = InputKind::Force;
        in.force = m.value;
        feed(s, in, reset);
    }

    msg::ForceReply reply{};
    reply.runId = s.runId;
    reply.generation = s.generation;
    reply.run = s.run;
    const Joints& j = s.lastTargets;
    reply.targets[0] = j.thumb;
    reply.targets[1] = j.index;
    reply.targets[2] = j.middle;
    reply.targets[3] = j.ring;
    reply.targets[4] = j.little;
    // The limit step() gave for the current state; zero whenever no run is active.
    reply.forceLimit = s.run == msg::Run::Running ? s.lastForceLimit : 0;
    MsgReply(rcvid, EOK, &reply, sizeof reply);
}

void onAuthorize(Supervisor& s, rcvid_t rcvid, const msg::Authorize& m) {
    if (m.role == msg::Role::Producer) {
        s.producer = Session{m.pid, -1};
        say(s, "producer session replaced: pid %d", static_cast<int>(m.pid));
        if (s.run == msg::Run::Running) {
            Input in{};
            in.kind = InputKind::ReplaceSession;
            feed(s, in);
        }
    } else if (m.role == msg::Role::ForceSource) {
        s.forceSource = Session{m.pid, -1};
        say(s, "force source authorized: pid %d", static_cast<int>(m.pid));
    } else {
        MsgError(rcvid, EINVAL);
        return;
    }
    MsgReply(rcvid, EOK, nullptr, 0);
}

void onRestart(Supervisor& s, rcvid_t rcvid) {
    say(s, "restart requested: run %u ended (%s). Waiting for a fresh force reading.", s.runId,
        kRunNames[static_cast<int>(s.run)]);
    s.run = msg::Run::WaitingForForce;
    s.failReason = msg::FailReason::None;
    s.haveForce = false;
    s.state = initialState();
    s.lastTargets = s.state.joints;
    s.lastForceLimit = 0;
    MsgReply(rcvid, EOK, nullptr, 0);
}

void onStatus(const Supervisor& s, rcvid_t rcvid) {
    msg::StatusReply r{};
    r.runId = s.runId;
    r.run = s.run;
    r.failReason = s.failReason;
    r.mode = static_cast<std::uint8_t>(s.state.mode);
    r.origin = static_cast<std::uint8_t>(s.state.origin);
    r.startup = s.state.startup;
    r.target = s.state.target;
    r.validStreak = s.state.validStreak;
    r.holdTicks = s.state.holdTicks;
    r.ticksSinceValid = s.state.ticksSinceValid;
    r.lastForce = s.state.lastForce;
    r.thumb = s.state.joints.thumb;
    r.activations = s.activations;
    r.unauthorized = s.unauthorized;
    r.commandsNoRun = s.commandsNoRun;
    r.maxForceAgeUs = s.maxForceAgeUs;
    r.receivePriority = s.receivePriority;
    MsgReply(rcvid, EOK, &r, sizeof r);
}

long optNum(bool has, std::uint32_t v) { return has ? static_cast<long>(v) : -1; }

bool writeLogs(const Supervisor& s, const std::string& prefix) {
    FILE* trace = fopen((prefix + ".trace").c_str(), "w");
    FILE* times = fopen((prefix + ".times").c_str(), "w");
    if (trace == nullptr || times == nullptr) return false;
    for (const Record& r : s.records) {
        if (r.reset) {
            fputs("R\n", trace);
            fputs("R\n", times);
        }
        const Input& i = r.input;
        long a = 0, b = 0, c = 0;
        if (i.kind == InputKind::Command) {
            a = i.seq;
            b = i.gesture;
            c = i.confidence;
        } else if (i.kind == InputKind::Force) {
            a = i.force;
        }
        const State& t = r.state;
        const Output& o = r.output;
        fprintf(trace,
                "%d %ld %ld %ld %d %d %u %u %ld %u %u %ld %u %u %u %u %u %u %u %d %u %u %u %u %u %u %d %d\n",
                static_cast<int>(i.kind), a, b, c, static_cast<int>(t.mode),
                static_cast<int>(t.origin), t.ticksSinceValid, t.validStreak,
                optNum(t.hasPending, t.pendingTarget), t.releaseStreak, t.holdTicks,
                optNum(t.hasLastSeq, t.lastSeq), t.target, t.joints.thumb, t.joints.index,
                t.joints.middle, t.joints.ring, t.joints.little, t.lastForce, t.startup ? 1 : 0,
                o.joints.thumb, o.joints.index, o.joints.middle, o.joints.ring, o.joints.little,
                o.forceLimit, static_cast<int>(o.reply), static_cast<int>(o.event));
        fprintf(times, "%" PRIu64 "\n", r.timeUs);
    }
    return fclose(trace) == 0 && fclose(times) == 0;
}

[[noreturn]] void die(const char* what) {
    fprintf(stderr, "supervisor: %s: %s\n", what, strerror(errno));
    exit(EXIT_FAILURE);
}

union Incoming {
    std::uint16_t type;
    _pulse pulse;
    msg::Command command;
    msg::Force force;
    msg::Authorize authorize;
    msg::Simple simple;
    char raw[128];
};

}  // namespace

int main(int argc, char** argv) {
    std::string prefix = "supervisor";
    for (int opt; (opt = getopt(argc, argv, "o:")) != -1;) {
        if (opt == 'o') prefix = optarg;
        else return EXIT_FAILURE;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);

    Supervisor s;
    s.startNs = nowNs();
    s.launcher = getppid();
    s.records.reserve(kMaxRecords);

    // Fixed priority, set explicitly. The channel is created with FIXED_PRIORITY so the
    // receive loop does not take on the priority of whoever sends to it.
    sched_param sp{};
    sp.sched_priority = kSupervisorPriority;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) die("pthread_setschedparam");

    const int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_DISCONNECT | _NTO_CHF_SENDER_LEN);
    if (chid == -1) die("ChannelCreate");
    dispatch_t* dpp = dispatch_create_channel(chid, 0);
    if (dpp == nullptr) die("dispatch_create_channel");
    name_attach_t* attach = name_attach(dpp, msg::kSupervisorName, 0);
    if (attach == nullptr) die("name_attach");

    const int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) die("ConnectAttach");
    sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, kSupervisorPriority, kTickPulse, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) die("timer_create");
    itimerspec its{};
    its.it_value.tv_nsec = static_cast<long>(p::tickMs) * 1000000L;
    its.it_interval.tv_nsec = static_cast<long>(p::tickMs) * 1000000L;
    if (timer_settime(timer, 0, &its, nullptr) == -1) die("timer_settime");

    say(s, "ready: channel %d, priority %d, tick %u ms, launcher pid %d", chid, kSupervisorPriority,
        p::tickMs, static_cast<int>(s.launcher));

    bool quit = false;
    while (!quit) {
        Incoming in;
        _msg_info info;
        const rcvid_t rcvid = MsgReceive(chid, &in, sizeof in, &info);
        if (rcvid == -1) die("MsgReceive");

        sched_param cur{};
        SchedGet(0, 0, &cur);
        s.receivePriority = static_cast<std::uint32_t>(cur.sched_curpriority);

        if (rcvid == 0) {
            if (in.pulse.code == kTickPulse) {
                s.timerOverruns += static_cast<std::uint64_t>(timer_getoverrun(timer));
                onTick(s);
            } else if (in.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(in.pulse.scoid);
            }
            continue;
        }
        if (in.type == _IO_CONNECT) {  // name_open
            MsgReply(rcvid, EOK, nullptr, 0);
            continue;
        }

        switch (in.type) {
            case msg::kCommand:
                onCommand(s, rcvid, info, in.command);
                break;
            case msg::kForce:
                onForce(s, rcvid, info, in.force);
                break;
            case msg::kAuthorize:
            case msg::kRestart:
            case msg::kStatus:
            case msg::kQuit:
                // Launcher-only requests. The launcher is this process's parent; the
                // kernel reports both pids, the message cannot claim either.
                if (info.pid != s.launcher) {
                    refuse(s, rcvid, info, "launcher request");
                } else if (in.type == msg::kAuthorize) {
                    onAuthorize(s, rcvid, in.authorize);
                } else if (in.type == msg::kRestart) {
                    onRestart(s, rcvid);
                } else if (in.type == msg::kStatus) {
                    onStatus(s, rcvid);
                } else {
                    MsgReply(rcvid, EOK, nullptr, 0);
                    quit = true;
                }
                break;
            default:
                MsgError(rcvid, ENOSYS);
                break;
        }
    }

    timer_delete(timer);
    say(s, "exit: %zu inputs logged%s, %" PRIu64 " timer overruns, max force age %u us, "
           "%u refused messages",
        s.records.size(), s.recordsFull ? " (LOG FULL, later inputs missing)" : "",
        s.timerOverruns, s.maxForceAgeUs, s.unauthorized);
    if (!writeLogs(s, prefix)) die("writing logs");
    name_detach(attach, 0);
    return s.recordsFull ? EXIT_FAILURE : EXIT_SUCCESS;
}
