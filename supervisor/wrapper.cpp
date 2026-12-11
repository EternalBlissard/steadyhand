// Supervisor process: the QNX wrapper around the pure state machine in step.cpp.
//
//   supervisor [-o <output-prefix> [-n <records>]] [-e <entries>] [-u]
//
// With -o the run is an audit run: every step() input is kept in the step log, up to
// <records> (default and upper limit kMaxRecords), and written at exit. Without -o it is a
// demo run: no step log, no files, and no model-agreement claim can be made for it.
//
// One thread, one channel, one receive loop. Inputs are handled one at a time in the
// order MsgReceive returns them, and that order is the order of the log.
//
// Events (what the stdout lines say, as fixed-size entries) also go into a private ring of
// <entries> entries (default and upper limit EventRing::kMaxCapacity). The launcher reads
// them in batches with kEvents: answered at once from what is held, at most
// kEventBatchMax entries per request and kEventReadsPerTick ring reads per tick, further
// requests in that tick answered "throttled" without touching the ring. The request never
// reaches step() and changes nothing in the run control, so it is also answered while
// FAILED. The ring never feeds back into any decision.
//
// Around the state machine sit the things it has no notion of:
//   * who may send what (process identity comes from the kernel, never from the message)
//   * the run lifecycle: no run until the force source has echoed the pending run id on
//     a fresh force reading; stale or invalid force latches Failed until the launcher
//     asks for a restart
//   * source receipts: the source registers each window it hands to the producer and is
//     answered at once with an id (the supervisor never calls the source and never waits
//     for it); a command must cite a registered, unused, unexpired receipt for a later
//     window than the last one cited, or step() gets the input Rejected in its place. A
//     registration is not a step() input and has no line in the step log. A receipt shows
//     that a fresh window was available, never that the producer used it. With -u receipts
//     are not required: the receipt id of a command is not looked at, and the ready line
//     and the status reply say so.
// Those decisions are made in run_control.cpp, which has no QNX calls and is tested on
// the host. This file decodes messages, asks the run control, applies what it returns
// (calls step() when an input comes back, sends the reply) and records. It also owns the
// 10 ms tick, delivered as a timer pulse.
// It never changes the state machine's state except by calling step().
//
// Outputs:
//   stdout                  one line per event, mode change or wrapper decision
//   <prefix>.trace          every step() input with the resulting state and output, in
//                           the format of lean/TraceGen.lean, so the host can replay it
//   <prefix>.times          one line per trace line: microseconds since start, then the
//                           force sample number on a force line and -1 on any other
//   <prefix>.meas           for measurement (tests/measure_report.py): first line
//                           `start <CLOCK_MONOTONIC ns the times count from>`, then one
//                           line per force input: its sample number and the age in
//                           microseconds the wrapper computed for it when it handled it,
//                           and after all of those one line per command of the producer
//                           session that became a step() input (Command or Rejected), in
//                           the order of the step log: `c <seq> <admission number> <ageUs> <behind>`
//                           (msg::Admission; the age of the cited window and the number
//                           of registrations stored after the cited one, as the run
//                           control recorded them: run_control.h, Effects). Like the
//                           rest, kept in memory and written at exit
// Records are kept in memory and written at exit, so logging never blocks the loop.
// If the step log fills, control continues unchanged; both files end with a line
// INCOMPLETE, the trace checker rejects the file, and the exit status is a failure.
//
// Not done here yet: the actuator rewarm after restart, kernel-trace evidence, security
// policy. Timer overruns are counted, not compensated. A command that was not admitted
// makes no entry in the event ring.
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
#include "../common/sched.h"
#include "event_ring.h"
#include "run_control.h"
#include "step.h"

using namespace steadyhand;
namespace p = steadyhand::params;

namespace {

constexpr int kSupervisorPriority = sched::kSupervisor.priority;   // 40: fixtures/scenario.cpp checks the number
constexpr int kTickPulse = _PULSE_CODE_MINAVAIL + 1;
constexpr std::size_t kMaxRecords = 400000;
// Event requests that read the ring between two ticks; the rest are answered "throttled".
constexpr std::uint32_t kEventReadsPerTick = 4;

const char* const kModeNames[] = {"ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING"};
const char* const kEventNames[] = {"enteredHold",     "enteredRelax",   "holdTimeout",
                                   "recoveryStarted", "recoveryFailed", "recovered",
                                   "targetChanged",   "commandRejected", "sessionReplaced"};
const char* const kRunNames[] = {"WAITING_FOR_FORCE", "RUNNING", "FAILED"};
const char* const kFailNames[] = {"none",           "force stale",          "force sample order",
                                  "force timestamp in the future", "force out of range",
                                  "force message malformed"};
// Indexed by msg::Admission and msg::Registered.
const char* const kAdmissionNames[] = {"not checked", "admitted", "no receipt cited", "receipt unknown",
                                       "receipt already used", "receipt expired",
                                       "receipt's window stamped in the future",
                                       "receipt's window not later than the last one cited"};
const char* const kRegisteredNames[] = {"ok", "no run", "reader is not the producer",
                                        "hop not above the last one registered",
                                        "window stamped in the future", "message malformed",
                                        "no receipt id left"};

struct Record {
    bool reset;  // a new run starts here: the state machine was set to its initial state
    Input input;
    State state;
    Output output;
    std::uint64_t timeUs;
    long sampleSeq;  // force input: the sender's sample number; otherwise -1. Log only.
    std::uint32_t forceAgeUs;  // force input: the age onForce() computed; otherwise 0. Log only.
    // A command of the producer session (input Command or Rejected); otherwise 0. Log only.
    std::uint32_t commandSeq;
    std::uint32_t receiptAgeUs;  // ends at the largest value the type holds
    std::uint32_t receiptsBehind;
    std::uint8_t admission;
};

// What onCommand() hands to the step log beside the input. Log only.
struct CommandNote {
    std::uint32_t seq;
    std::uint32_t receiptAgeUs;
    std::uint32_t receiptsBehind;
    std::uint8_t admission;
};

struct Supervisor {
    explicit Supervisor(std::size_t ringEntries) : events(ringEntries) {}

    State state = initialState();
    rc::Lifecycle lc;  // run status, sessions, last force sample: owned by run_control
    std::uint32_t generation = 0;
    Joints lastTargets{0, 0, 0, 0, 0};
    std::uint32_t lastForceLimit = 0;

    std::uint32_t activations = 0;
    std::uint32_t unauthorized = 0;
    std::uint32_t commandsNoRun = 0;
    std::uint32_t maxForceAgeUs = 0;
    std::uint32_t receivePriority = 0;
    std::uint64_t timerOverruns = 0;

    // Valid samples answered "waiting" since start or the last restart. Status only.
    std::uint32_t forceWaiting = 0;
    std::uint32_t lastWaitingForce = 0;
    std::uint32_t lastWaitingEcho = 0;

    // Source receipts: counts for the exit line, and which reasons were already said (one
    // bit per msg::Admission and msg::Registered value) so that a repeated reason cannot
    // flood the output. No decision reads these.
    std::uint32_t receiptsRegistered = 0;
    std::uint32_t registrationsNotStored = 0;
    std::uint32_t commandsNotAdmitted = 0;
    std::uint32_t admissionSaid = 0;
    std::uint32_t registeredSaid = 0;

    // Event ring and its reader limits. Written by note(), read only by onEvents().
    EventRing events;
    std::uint32_t ticks = 0;              // timer pulses handled since start
    std::uint32_t eventReadsThisTick = 0;
    std::uint32_t eventsThrottled = 0;

    std::uint64_t startNs = 0;
    // Step log. capacity 0: demo run, nothing is recorded. Nothing outside the logging
    // code reads these; no decision or reply depends on them.
    std::size_t capacity = 0;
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

// One entry in the event ring, stamped with the current run id and tick count.
void note(Supervisor& s, msg::EventKind kind, std::uint16_t code, std::uint32_t a = 0, std::uint32_t b = 0) {
    s.events.push(kind, code, a, b, s.lc.runId, s.ticks);
}

// The only place the state machine advances.
Output feed(Supervisor& s, const Input& input, bool reset = false, long sampleSeq = -1,
            std::uint32_t forceAgeUs = 0, const CommandNote& command = CommandNote{}) {
    const Mode before = s.state.mode;
    const StepResult r = step(s.state, input);
    s.state = r.state;
    s.lastTargets = r.output.joints;
    s.lastForceLimit = r.output.forceLimit;
    ++s.generation;

    if (s.records.size() < s.capacity) {
        s.records.push_back({reset, input, r.state, r.output, sinceStartUs(s), sampleSeq, forceAgeUs,
                             command.seq, command.receiptAgeUs, command.receiptsBehind, command.admission});
    } else if (s.capacity != 0) {
        s.recordsFull = true;
    }

    if (r.output.event == Event::Recovered) ++s.activations;
    if (r.output.event != Event::None || before != r.state.mode) {
        // Event::None is -1, so a mode change without an event has code 0xFFFF.
        note(s, msg::EventKind::Step, static_cast<std::uint16_t>(r.output.event),
             static_cast<std::uint32_t>(before), static_cast<std::uint32_t>(r.state.mode));
        say(s, "%-10s -> %-10s event=%s", kModeNames[static_cast<int>(before)],
            kModeNames[static_cast<int>(r.state.mode)],
            r.output.event == Event::None ? "-" : kEventNames[static_cast<int>(r.output.event)]);
    }
    return r.output;
}

// Identity as plain numbers for the run control. The pid and server connection id come
// from the kernel's message info, never from the message.
rc::RunEvent eventFrom(rc::EventKind kind, const _msg_info& info) {
    rc::RunEvent ev;
    ev.kind = kind;
    ev.senderPid = static_cast<std::int32_t>(info.pid);
    ev.senderScoid = static_cast<std::int32_t>(info.scoid);
    ev.msgLen = static_cast<std::size_t>(info.srcmsglen);
    return ev;
}

void sayFailed(Supervisor& s) {
    note(s, msg::EventKind::RunFailed, static_cast<std::uint16_t>(s.lc.failReason));
    say(s, "RUN %u FAILED: %s. Commands disabled until restart.", s.lc.runId,
        kFailNames[static_cast<int>(s.lc.failReason)]);
}

void refuse(Supervisor& s, rcvid_t rcvid, const _msg_info& info, std::uint16_t type, const char* what) {
    ++s.unauthorized;
    note(s, msg::EventKind::Refused, type, static_cast<std::uint32_t>(info.pid));
    say(s, "REFUSED %s from pid %d: not the authorized sender", what, static_cast<int>(info.pid));
    MsgError(rcvid, EPERM);
}

void onTick(Supervisor& s) {
    ++s.ticks;
    s.eventReadsThisTick = 0;
    const rc::Effects fx = rc::handle(s.lc, rc::RunEvent{}, nowNs());
    if (fx.runFailed) sayFailed(s);
    if (fx.input) feed(s, *fx.input);
}

void onCommand(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const msg::Command& m) {
    rc::RunEvent ev = eventFrom(rc::EventKind::Command, info);
    ev.command = m;
    const rc::Effects fx = rc::handle(s.lc, ev, nowNs());
    if (fx.reply == rc::ReplyKind::Refused) {
        refuse(s, rcvid, info, msg::kCommand, "command");
        return;
    }
    msg::CommandReply reply{};
    reply.runId = s.lc.runId;
    reply.admission = fx.admission;
    if (fx.admission != msg::Admission::NotChecked && fx.admission != msg::Admission::Admitted) {
        // The run control has turned the command into the input Rejected. Each reason is
        // said the first time it occurs; all are counted.
        ++s.commandsNotAdmitted;
        const std::uint32_t bit = 1u << static_cast<unsigned>(fx.admission);
        if ((s.admissionSaid & bit) == 0) {
            s.admissionSaid |= bit;
            say(s, "command not admitted: %s (receipt id %" PRIu64 "); later ones of this kind are only counted",
                kAdmissionNames[static_cast<int>(fx.admission)], m.receiptId);
        }
    }
    if (fx.reply == rc::ReplyKind::NoRun) {
        ++s.commandsNoRun;
    } else if (fx.input) {
        // For the measurement lines only: what the run control recorded about the receipt.
        constexpr std::uint64_t kMax32 = 0xFFFFFFFFull;
        const std::uint64_t ageUs = fx.receiptAgeNs / 1000;
        const CommandNote command{m.seq, static_cast<std::uint32_t>(ageUs < kMax32 ? ageUs : kMax32),
                                  static_cast<std::uint32_t>(fx.receiptsBehind < kMax32 ? fx.receiptsBehind : kMax32),
                                  static_cast<std::uint8_t>(fx.admission)};
        const Output out = feed(s, *fx.input, false, -1, 0, command);
        reply.reply = static_cast<std::uint16_t>(out.reply);
    }
    reply.run = s.lc.run;
    reply.mode = static_cast<std::uint8_t>(s.state.mode);
    MsgReply(rcvid, EOK, &reply, sizeof reply);
}

void onForce(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const msg::Force& m) {
    rc::RunEvent ev = eventFrom(rc::EventKind::Force, info);
    ev.force = m;
    const std::uint64_t now = nowNs();
    const rc::Effects fx = rc::handle(s.lc, ev, now);
    if (fx.reply == rc::ReplyKind::Refused) {
        refuse(s, rcvid, info, msg::kForce, "force sample");
        return;
    }

    if (fx.runFailed) sayFailed(s);
    if (fx.ignoredSample != msg::FailReason::None)
        say(s, "force sample ignored: %s", kFailNames[static_cast<int>(fx.ignoredSample)]);
    if (fx.waitingForEcho) {
        // Not a model input: no step, no log record. Said once per pending run, so a
        // source that never echoes cannot flood the output.
        if (s.forceWaiting == 0)
            say(s, "force sample answered waiting, pending run %u (value %u, echo %u)",
                s.lc.pendingRunId, m.value, m.runEcho);
        ++s.forceWaiting;
        s.lastWaitingForce = m.value;
        s.lastWaitingEcho = m.runEcho;
    }
    if (fx.input) {
        const auto ageUs = static_cast<std::uint32_t>((now - m.timestampNs) / 1000);
        if (fx.startRun) {
            s.generation = 0;
            s.activations = 0;
            s.maxForceAgeUs = 0;
            s.state = initialState();
            s.events.startRun();
            note(s, msg::EventKind::RunStarted, 0, m.value);
            say(s, "RUN %u started on a fresh force reading echoing it (value %u, age %u us)",
                s.lc.runId, m.value, ageUs);
        }
        if (ageUs > s.maxForceAgeUs) s.maxForceAgeUs = ageUs;
        feed(s, *fx.input, fx.startRun, static_cast<long>(m.sampleSeq), ageUs);
    }

    msg::ForceReply reply{};
    reply.runId = s.lc.runId;
    reply.generation = s.generation;
    reply.run = s.lc.run;
    const Joints& j = s.lastTargets;
    reply.targets[0] = j.thumb;
    reply.targets[1] = j.index;
    reply.targets[2] = j.middle;
    reply.targets[3] = j.ring;
    reply.targets[4] = j.little;
    // The limit step() gave for the current state; zero whenever no run is active.
    reply.forceLimit = s.lc.run == msg::Run::Running ? s.lastForceLimit : 0;
    reply.pendingRunId = s.lc.run == msg::Run::WaitingForForce ? s.lc.pendingRunId : 0;
    MsgReply(rcvid, EOK, &reply, sizeof reply);
}

// One window registration from the source, answered at once. Never a step() input.
void onReceipt(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const msg::Receipt& m) {
    rc::RunEvent ev = eventFrom(rc::EventKind::Receipt, info);
    ev.receipt = m;
    const rc::Effects fx = rc::handle(s.lc, ev, nowNs());
    if (fx.reply == rc::ReplyKind::Refused) {
        refuse(s, rcvid, info, msg::kReceipt, "window registration");
        return;
    }
    if (fx.registered == msg::Registered::Ok) {
        ++s.receiptsRegistered;
    } else {
        ++s.registrationsNotStored;
        const std::uint32_t bit = 1u << static_cast<unsigned>(fx.registered);
        if ((s.registeredSaid & bit) == 0) {
            s.registeredSaid |= bit;
            say(s, "window registration not stored: %s; later ones of this kind are only counted",
                kRegisteredNames[static_cast<int>(fx.registered)]);
        }
    }
    msg::ReceiptReply reply{};
    reply.receiptId = fx.receiptId;
    reply.runId = s.lc.runId;
    reply.run = s.lc.run;
    reply.result = fx.registered;
    MsgReply(rcvid, EOK, &reply, sizeof reply);
}

void onAuthorize(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const msg::Authorize& m) {
    rc::RunEvent ev = eventFrom(rc::EventKind::Authorize, info);
    ev.authorize = m;
    const rc::Effects fx = rc::handle(s.lc, ev, nowNs());
    if (fx.reply == rc::ReplyKind::Refused) {
        refuse(s, rcvid, info, msg::kAuthorize, "launcher request");
        return;
    }
    if (fx.reply == rc::ReplyKind::Invalid) {
        MsgError(rcvid, EINVAL);
        return;
    }
    if (m.role == msg::Role::Producer) {
        say(s, "producer session replaced: pid %d", static_cast<int>(m.pid));
        if (fx.input) feed(s, *fx.input);
    } else if (m.role == msg::Role::Source) {
        say(s, "source authorized: pid %d", static_cast<int>(m.pid));
    } else {
        say(s, "force source authorized: pid %d", static_cast<int>(m.pid));
    }
    MsgReply(rcvid, EOK, nullptr, 0);
}

void onRestart(Supervisor& s, rcvid_t rcvid, const _msg_info& info) {
    const msg::Run ended = s.lc.run;
    const rc::Effects fx = rc::handle(s.lc, eventFrom(rc::EventKind::Restart, info), nowNs());
    if (fx.reply == rc::ReplyKind::Refused) {
        refuse(s, rcvid, info, msg::kRestart, "launcher request");
        return;
    }
    note(s, msg::EventKind::RestartRequested, static_cast<std::uint16_t>(ended), s.lc.pendingRunId);
    say(s, "restart requested: run %u ended (%s). Pending run %u waits for its echo.", s.lc.runId,
        kRunNames[static_cast<int>(ended)], s.lc.pendingRunId);
    s.forceWaiting = 0;
    s.lastWaitingForce = 0;
    s.lastWaitingEcho = 0;
    s.state = initialState();
    s.lastTargets = s.state.joints;
    s.lastForceLimit = 0;
    MsgReply(rcvid, EOK, nullptr, 0);
}

// Status, events and quit: launcher only, and they change nothing in the run control.
bool launcherMayAsk(Supervisor& s, rcvid_t rcvid, const _msg_info& info, std::uint16_t type) {
    const rc::Effects fx = rc::handle(s.lc, eventFrom(rc::EventKind::Query, info), nowNs());
    if (fx.reply != rc::ReplyKind::Refused) return true;
    refuse(s, rcvid, info, type, "launcher request");
    return false;
}

// One batch from the ring, answered at once. Work per request: a binary search and at
// most kEventBatchMax copies; beyond kEventReadsPerTick requests since the last tick, not
// even that.
void onEvents(Supervisor& s, rcvid_t rcvid, const _msg_info& info, const msg::EventsRequest& m) {
    if (static_cast<std::size_t>(info.srcmsglen) != sizeof(msg::EventsRequest)) {
        MsgError(rcvid, EINVAL);
        return;
    }
    msg::EventsReply r{};
    r.runId = s.lc.runId;
    r.run = s.lc.run;
    if (s.eventReadsThisTick >= kEventReadsPerTick) {
        ++s.eventsThrottled;
        r.flags = msg::kEventsThrottled;
        r.oldest = s.events.oldest();
        r.latest = s.events.latest();
        r.next = m.from;
    } else {
        ++s.eventReadsThisTick;
        s.events.read(m.from, r);
    }
    MsgReply(rcvid, EOK, &r, offsetof(msg::EventsReply, events) + r.count * sizeof(msg::EventEntry));
}

void onStatus(const Supervisor& s, rcvid_t rcvid) {
    msg::StatusReply r{};
    r.runId = s.lc.runId;
    r.run = s.lc.run;
    r.failReason = s.lc.failReason;
    r.mode = static_cast<std::uint8_t>(s.state.mode);
    r.origin = static_cast<std::uint8_t>(s.state.origin);
    r.startup = s.state.startup;
    r.receipts = s.lc.receiptsRequired ? 1 : 0;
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
    r.pendingRunId = s.lc.run == msg::Run::WaitingForForce ? s.lc.pendingRunId : 0;
    r.forceWaiting = s.forceWaiting;
    r.lastWaitingForce = s.lastWaitingForce;
    r.lastWaitingEcho = s.lastWaitingEcho;
    r.fingers[0] = s.state.joints.index;
    r.fingers[1] = s.state.joints.middle;
    r.fingers[2] = s.state.joints.ring;
    r.fingers[3] = s.state.joints.little;
    MsgReply(rcvid, EOK, &r, sizeof r);
}

long optNum(bool has, std::uint32_t v) { return has ? static_cast<long>(v) : -1; }

bool writeLogs(const Supervisor& s, const std::string& prefix) {
    FILE* trace = fopen((prefix + ".trace").c_str(), "w");
    FILE* times = fopen((prefix + ".times").c_str(), "w");
    FILE* meas = fopen((prefix + ".meas").c_str(), "w");
    if (trace == nullptr || times == nullptr || meas == nullptr) return false;
    fprintf(meas, "start %" PRIu64 "\n", s.startNs);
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
        fprintf(times, "%" PRIu64 " %ld\n", r.timeUs, r.sampleSeq);
        if (i.kind == InputKind::Force) fprintf(meas, "%ld %u\n", r.sampleSeq, r.forceAgeUs);
    }
    // The command lines come after every force line: a reader that walks the force lines
    // beside the step log (fixtures/scenario.cpp) never meets one.
    for (const Record& r : s.records) {
        const InputKind kind = r.input.kind;
        if (kind == InputKind::Command || kind == InputKind::Rejected)
            fprintf(meas, "c %u %u %u %u\n", r.commandSeq, static_cast<unsigned>(r.admission), r.receiptAgeUs,
                    r.receiptsBehind);
    }
    if (s.recordsFull) {
        // Later inputs are missing: say so in the files, which stay line-aligned.
        fputs("INCOMPLETE\n", trace);
        fputs("INCOMPLETE\n", times);
    }
    const bool measOk = fclose(meas) == 0;
    return fclose(trace) == 0 && fclose(times) == 0 && measOk;
}

[[noreturn]] void die(const char* what) {
    fprintf(stderr, "supervisor: %s: %s\n", what, strerror(errno));
    exit(EXIT_FAILURE);
}

// A whole decimal number within [lo, hi], or a message on stderr.
bool countOption(char opt, const char* text, std::size_t lo, std::size_t hi, std::size_t& out) {
    char* end = nullptr;
    errno = 0;
    const unsigned long long n = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || text[0] == '-' || n < lo || n > hi) {
        fprintf(stderr, "supervisor: -%c must be between %zu and %zu\n", opt, lo, hi);
        return false;
    }
    out = static_cast<std::size_t>(n);
    return true;
}

union Incoming {
    std::uint16_t type;
    _pulse pulse;
    msg::Command command;
    msg::Force force;
    msg::Receipt receipt;
    msg::Authorize authorize;
    msg::Simple simple;
    msg::EventsRequest events;
    char raw[128];
};

}  // namespace

int main(int argc, char** argv) {
    std::string prefix;
    bool audit = false;
    std::size_t capacity = kMaxRecords;
    std::size_t ringEntries = EventRing::kMaxCapacity;
    bool receiptsRequired = true;
    for (int opt; (opt = getopt(argc, argv, "o:n:e:u")) != -1;) {
        if (opt == 'o') {
            prefix = optarg;
            audit = true;
        } else if (opt == 'n') {
            if (!countOption('n', optarg, 1, kMaxRecords, capacity)) return EXIT_FAILURE;
        } else if (opt == 'e') {
            if (!countOption('e', optarg, EventRing::kMinCapacity, EventRing::kMaxCapacity, ringEntries))
                return EXIT_FAILURE;
        } else if (opt == 'u') {
            receiptsRequired = false;
        } else {
            return EXIT_FAILURE;
        }
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);

    Supervisor s(ringEntries);
    s.startNs = nowNs();
    s.lc.launcher = static_cast<std::int32_t>(getppid());
    s.lc.receiptsRequired = receiptsRequired;
    if (audit) {
        s.capacity = capacity;
        s.records.reserve(capacity);
    }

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

    char logMode[64];
    if (audit) snprintf(logMode, sizeof logMode, "%zu records (audit run)", s.capacity);
    else snprintf(logMode, sizeof logMode, "none (demo run, not model-checked)");
    say(s, "ready: channel %d, priority %d, tick %u ms, launcher pid %d, step log: %s, receipts: %s", chid,
        kSupervisorPriority, p::tickMs, static_cast<int>(s.lc.launcher), logMode,
        receiptsRequired ? "required" : "not required (-u)");
    say(s, "receipts: at most %zu held, a window older than %u ms admits no command", rc::Receipts::kCapacity,
        p::receiptMaxAgeMs);
    say(s, "event ring: %zu entries, at most %u per request, %u reads per tick", s.events.capacity(),
        msg::kEventBatchMax, kEventReadsPerTick);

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
            case msg::kReceipt:
                onReceipt(s, rcvid, info, in.receipt);
                break;
            // Launcher-only requests; the run control checks the sender.
            case msg::kAuthorize:
                onAuthorize(s, rcvid, info, in.authorize);
                break;
            case msg::kRestart:
                onRestart(s, rcvid, info);
                break;
            case msg::kStatus:
                if (launcherMayAsk(s, rcvid, info, msg::kStatus)) onStatus(s, rcvid);
                break;
            case msg::kEvents:
                if (launcherMayAsk(s, rcvid, info, msg::kEvents)) onEvents(s, rcvid, info, in.events);
                break;
            case msg::kQuit:
                if (launcherMayAsk(s, rcvid, info, msg::kQuit)) {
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
    // Not "exit: ...": the checkers read that prefix as the one closing line below.
    say(s, "receipts at exit: %s, %u registered, %u registrations not stored, %u commands not admitted",
        receiptsRequired ? "required" : "not required (-u)", s.receiptsRegistered, s.registrationsNotStored,
        s.commandsNotAdmitted);
    if (audit) {
        say(s, "exit: %zu inputs logged%s, %" PRIu64 " timer overruns, max force age %u us, "
               "%u refused messages, %u event requests throttled",
            s.records.size(), s.recordsFull ? " (LOG INCOMPLETE, later inputs missing)" : "",
            s.timerOverruns, s.maxForceAgeUs, s.unauthorized, s.eventsThrottled);
        if (!writeLogs(s, prefix)) die("writing logs");
    } else {
        say(s, "exit: no step log (demo run), %" PRIu64 " timer overruns, max force age %u us, "
               "%u refused messages, %u event requests throttled",
            s.timerOverruns, s.maxForceAgeUs, s.unauthorized, s.eventsThrottled);
    }
    name_detach(attach, 0);
    return s.recordsFull ? EXIT_FAILURE : EXIT_SUCCESS;
}
