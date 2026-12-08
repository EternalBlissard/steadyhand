// Host tests for the supervisor's run control (supervisor/run_control.cpp): force
// validation at each boundary, session accept/refuse/replace, the run lifecycle, and the
// number ranges of the step inputs (field widths as static_asserts, commands at the edges).
//
//   run_control_test
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdio>
#include <limits>
#include <string>
#include <type_traits>

#include "../common/messages.h"
#include "../common/params.h"
#include "../supervisor/run_control.h"

using namespace steadyhand;
namespace p = steadyhand::params;
using rc::EventKind;
using rc::Lifecycle;
using rc::ReplyKind;
using rc::RunEvent;

namespace {

constexpr std::int32_t kLauncher = 100;
constexpr std::int32_t kProducer = 200;
constexpr std::int32_t kForceSrc = 300;
constexpr std::int32_t kStranger = 999;
constexpr std::uint64_t kMaxAgeNs = static_cast<std::uint64_t>(p::forceMaxAgeMs) * 1000000ull;
constexpr std::uint64_t kNow = 5000000000ull;

constexpr std::uint32_t kU32Max = std::numeric_limits<std::uint32_t>::max();

// ---- representation: the field types against the bounds of lean/Steadyhand/Bounds.lean ----
//
// `Bounded` and `State.Fits` there give an upper bound for every number of a state the
// model can reach; `Input.Fits` is what the model assumes of an input. Each C++ field
// must be an unsigned type that holds its bound. kJointMax is `jointMax` of Bounds.lean.

constexpr std::uint64_t kJointMax = 900;

template <class T>
constexpr bool holds(std::uint64_t bound) {
    return std::is_integral_v<T> && std::is_unsigned_v<T> && !std::is_same_v<T, bool> &&
           std::numeric_limits<T>::max() >= bound;
}
// A message field copied into a step input: unsigned and no wider than its destination.
template <class From, class To>
constexpr bool copiesInto() {
    return std::is_integral_v<From> && std::is_unsigned_v<From> && std::is_unsigned_v<To> &&
           std::numeric_limits<From>::digits <= std::numeric_limits<To>::digits;
}

// State: counters stop at counterMax (satSucc).
static_assert(holds<decltype(State::ticksSinceValid)>(p::counterMax));
static_assert(holds<decltype(State::holdTicks)>(p::counterMax));
static_assert(holds<decltype(State::validStreak)>(p::counterMax));
static_assert(holds<decltype(State::releaseStreak)>(p::counterMax));
// State: the target and a pending candidate are gesture numbers below nGestures.
static_assert(holds<decltype(State::target)>(p::nGestures - 1));
static_assert(holds<decltype(State::pendingTarget)>(p::nGestures - 1));
// Joints: at most kJointMax, and the unguarded `cur + rate` in step.cpp must fit as well.
static_assert(holds<decltype(Joints::thumb)>(kJointMax + p::maxJointRate));
static_assert(holds<decltype(Joints::index)>(kJointMax + p::maxJointRate));
static_assert(holds<decltype(Joints::middle)>(kJointMax + p::maxJointRate));
static_assert(holds<decltype(Joints::ring)>(kJointMax + p::maxJointRate));
static_assert(holds<decltype(Joints::little)>(kJointMax + p::maxJointRate));
static_assert(kJointMax + p::relaxJointRate <= kJointMax + p::maxJointRate);
// State: copied from inputs, so anything below 2^32.
static_assert(holds<decltype(State::lastSeq)>(kU32Max));
static_assert(holds<decltype(State::lastForce)>(kU32Max));
// Input: anything below 2^32.
static_assert(holds<decltype(Input::seq)>(kU32Max));
static_assert(holds<decltype(Input::gesture)>(kU32Max));
static_assert(holds<decltype(Input::confidence)>(kU32Max));
static_assert(holds<decltype(Input::force)>(kU32Max));
// Output: the force limit is at most forceCap (force_cap in Proofs.lean).
static_assert(holds<decltype(Output::forceLimit)>(p::forceCap));
static_assert(std::is_same_v<decltype(Output::joints), Joints>);
static_assert(std::is_same_v<decltype(State::joints), Joints>);
// Wrapper rule 1: message fields are no wider than the input fields they are copied into.
static_assert(copiesInto<decltype(msg::Command::seq), decltype(Input::seq)>());
static_assert(copiesInto<decltype(msg::Command::gesture), decltype(Input::gesture)>());
static_assert(copiesInto<decltype(msg::Command::confidence), decltype(Input::confidence)>());
static_assert(copiesInto<decltype(msg::Force::value), decltype(Input::force)>());
// The parameters themselves (params_fit in Bounds.lean, on the C++ constants).
static_assert(p::counterMax < kU32Max && p::forceSensorMax < kU32Max);
static_assert(p::deadlineTicks < p::counterMax && p::holdTimeout < p::counterMax &&
              p::recoverN < p::counterMax && p::startupN < p::counterMax &&
              p::releaseStreak < p::counterMax);

int checks = 0;
int failures = 0;

void expect(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAIL %s\n", what.c_str());
    }
}

RunEvent tick() { return RunEvent{}; }

RunEvent force(std::uint32_t seq, std::uint64_t timestampNs, std::uint32_t value,
               std::int32_t pid = kForceSrc, std::int32_t scoid = 7,
               std::size_t len = sizeof(msg::Force)) {
    RunEvent e;
    e.kind = EventKind::Force;
    e.senderPid = pid;
    e.senderScoid = scoid;
    e.msgLen = len;
    e.force.type = msg::kForce;
    e.force.sampleSeq = seq;
    e.force.timestampNs = timestampNs;
    e.force.value = value;
    return e;
}

// The same sample, sent by a source that has reset for pending run `id`.
RunEvent echoed(RunEvent e, std::uint32_t id) {
    e.force.runEcho = id;
    return e;
}

RunEvent command(std::uint32_t seq, std::int32_t pid = kProducer, std::int32_t scoid = 5,
                 std::size_t len = sizeof(msg::Command)) {
    RunEvent e;
    e.kind = EventKind::Command;
    e.senderPid = pid;
    e.senderScoid = scoid;
    e.msgLen = len;
    e.command.type = msg::kCommand;
    e.command.seq = seq;
    e.command.gesture = 2;
    e.command.confidence = 30000;
    return e;
}

RunEvent authorize(msg::Role role, std::int32_t pid, std::int32_t sender = kLauncher) {
    RunEvent e;
    e.kind = EventKind::Authorize;
    e.senderPid = sender;
    e.msgLen = sizeof(msg::Authorize);
    e.authorize.type = msg::kAuthorize;
    e.authorize.role = role;
    e.authorize.pid = pid;
    return e;
}

RunEvent launcherRequest(EventKind kind, std::int32_t sender = kLauncher) {
    RunEvent e;
    e.kind = kind;
    e.senderPid = sender;
    return e;
}

// Launcher known, producer and force source authorized, no run yet.
Lifecycle authorized() {
    Lifecycle lc;
    lc.launcher = kLauncher;
    rc::handle(lc, authorize(msg::Role::Producer, kProducer), kNow);
    rc::handle(lc, authorize(msg::Role::ForceSource, kForceSrc), kNow);
    return lc;
}

// A run started by sample number 10, produced and received at kNow.
Lifecycle running() {
    Lifecycle lc = authorized();
    rc::handle(lc, echoed(force(10, kNow, 50), 1), kNow);
    return lc;
}

// ---- input ranges: the largest numbers a message can carry reach step() unchanged ----

void inputRanges() {
    struct Case {
        const char* name;
        std::uint32_t seq, gesture, confidence;
    };
    const Case cases[] = {
        {"seq at the largest 32-bit number", kU32Max, 2, 30000},
        {"gesture at the largest 32-bit number", 1, kU32Max, 30000},
        {"confidence at the largest 32-bit number", 1, 2, kU32Max},
        {"all three at the largest 32-bit number", kU32Max, kU32Max, kU32Max},
        {"all three zero", 0, 0, 0},
    };
    for (const Case& c : cases) {
        const std::string name = std::string("range: ") + c.name;
        Lifecycle lc = running();
        RunEvent e = command(c.seq);
        e.command.gesture = c.gesture;
        e.command.confidence = c.confidence;
        const rc::Effects fx = rc::handle(lc, e, kNow);
        expect(fx.reply == ReplyKind::Ok && fx.input && fx.input->kind == InputKind::Command,
               name + ": handed to step() as a command");
        expect(fx.input && fx.input->seq == c.seq && fx.input->gesture == c.gesture &&
                   fx.input->confidence == c.confidence,
               name + ": the input carries the same three values");
        expect(lc.run == msg::Run::Running && !fx.runFailed, name + ": the run goes on");
    }
    {   // a force value above the sensor maximum never becomes a step input, up to the top
        Lifecycle lc = running();
        const rc::Effects fx = rc::handle(lc, force(11, kNow, kU32Max), kNow);
        expect(!fx.input && fx.runFailed && lc.failReason == msg::FailReason::ForceRange,
               "range: force at the largest 32-bit number fails the run, no step input");
    }
}

// ---- force validation: each rejection reason at its boundary and one step inside ----

struct ForceCase {
    const char* name;
    std::uint32_t seq;
    std::uint64_t timestampNs;  // receipt time is kNow + 1 ms
    std::uint32_t value;
    std::size_t len;
    msg::FailReason expected;  // None: accepted
};

void forceValidation() {
    const std::uint64_t now = kNow + 1000000ull;
    const std::size_t size = sizeof(msg::Force);
    using F = msg::FailReason;
    const ForceCase cases[] = {
        {"plain good sample", 11, now, 50, size, F::None},
        // malformed size
        {"size exact", 11, now, 50, size, F::None},
        {"size one byte short", 11, now, 50, size - 1, F::ForceMalformed},
        {"size one byte long", 11, now, 50, size + 1, F::ForceMalformed},
        {"size zero", 11, now, 50, 0, F::ForceMalformed},
        // sample number must increase (last accepted is 10)
        {"sample number last+1", 11, now, 50, size, F::None},
        {"sample number equal to last", 10, now, 50, size, F::ForceOrder},
        {"sample number last-1", 9, now, 50, size, F::ForceOrder},
        // timestamp in the future
        {"timestamp equal to now", 11, now, 50, size, F::None},
        {"timestamp 1 ns ahead", 11, now + 1, 50, size, F::ForceTimestamp},
        // age strictly greater than forceMaxAgeMs
        {"age one ns under the limit", 11, now - kMaxAgeNs + 1, 50, size, F::None},
        {"age exactly the limit", 11, now - kMaxAgeNs, 50, size, F::None},
        {"age 1 ns over the limit", 11, now - kMaxAgeNs - 1, 50, size, F::ForceStale},
        // value above forceSensorMax
        {"value one under the sensor maximum", 11, now, p::forceSensorMax - 1, size, F::None},
        {"value at the sensor maximum", 11, now, p::forceSensorMax, size, F::None},
        {"value one over the sensor maximum", 11, now, p::forceSensorMax + 1, size, F::ForceRange},
        {"value at the largest 32-bit number", 11, now, kU32Max, size, F::ForceRange},
        // order of the checks when several fail at once
        {"malformed wins over everything", 10, now + 1, p::forceSensorMax + 1, size - 1, F::ForceMalformed},
        {"order wins over timestamp", 10, now + 1, p::forceSensorMax + 1, size, F::ForceOrder},
        {"timestamp wins over range", 11, now + 1, p::forceSensorMax + 1, size, F::ForceTimestamp},
        {"stale wins over range", 11, now - kMaxAgeNs - 1, p::forceSensorMax + 1, size, F::ForceStale},
    };

    for (const ForceCase& c : cases) {
        const std::string name = std::string("force: ") + c.name;
        const bool good = c.expected == F::None;

        // During a run: a bad sample latches Failed with its reason.
        Lifecycle lc = running();
        rc::Effects fx = rc::handle(lc, force(c.seq, c.timestampNs, c.value, kForceSrc, 7, c.len), now);
        expect(fx.reply == ReplyKind::Ok, name + " (running): reply ok");
        expect(fx.runFailed == !good, name + " (running): runFailed");
        expect(fx.input.has_value() == good, name + " (running): step input");
        expect(!fx.startRun, name + " (running): no new run");
        expect(lc.run == (good ? msg::Run::Running : msg::Run::Failed), name + " (running): run status");
        expect(lc.failReason == c.expected, name + " (running): fail reason");
        if (good) {
            expect(fx.input->kind == InputKind::Force && fx.input->force == c.value,
                   name + " (running): input carries the value");
            expect(lc.lastSampleSeq == c.seq && lc.lastSampleNs == c.timestampNs,
                   name + " (running): sample remembered");
        } else {
            expect(lc.lastSampleSeq == 10 && lc.lastSampleNs == kNow,
                   name + " (running): bad sample earns no freshness");
        }

        // Before a run: a bad sample is ignored and no run starts. (The sample-number
        // check needs an earlier sample, so that reason cannot occur here.)
        if (c.expected == F::ForceOrder) continue;
        Lifecycle w = authorized();
        fx = rc::handle(w, echoed(force(c.seq, c.timestampNs, c.value, kForceSrc, 7, c.len), 1), now);
        expect(fx.startRun == good, name + " (waiting): start run");
        expect(!fx.waitingForEcho, name + " (waiting): not answered as waiting for the echo");
        expect(fx.ignoredSample == c.expected, name + " (waiting): ignored reason");
        expect(!fx.runFailed, name + " (waiting): nothing to fail");
        expect(w.run == (good ? msg::Run::Running : msg::Run::WaitingForForce),
               name + " (waiting): run status");
        expect(w.failReason == F::None, name + " (waiting): no fail reason");
        expect(w.haveForce == good, name + " (waiting): haveForce");
    }
}

void tickStaleness() {
    {
        Lifecycle lc = authorized();
        const rc::Effects fx = rc::handle(lc, tick(), kNow);
        expect(!fx.input && !fx.runFailed && lc.run == msg::Run::WaitingForForce,
               "tick: nothing happens before a run");
    }
    {
        Lifecycle lc = running();
        const rc::Effects fx = rc::handle(lc, tick(), kNow + kMaxAgeNs);
        expect(fx.input && fx.input->kind == InputKind::Tick, "tick: age exactly the limit steps");
        expect(lc.run == msg::Run::Running, "tick: age exactly the limit keeps running");
    }
    {
        Lifecycle lc = running();
        const rc::Effects fx = rc::handle(lc, tick(), kNow + kMaxAgeNs - 1);
        expect(fx.input && lc.run == msg::Run::Running, "tick: age 1 ns under the limit steps");
    }
    {
        Lifecycle lc = running();
        rc::Effects fx = rc::handle(lc, tick(), kNow + kMaxAgeNs + 1);
        expect(!fx.input && fx.runFailed, "tick: age 1 ns over the limit fails the run");
        expect(lc.run == msg::Run::Failed && lc.failReason == msg::FailReason::ForceStale,
               "tick: stale force latches Failed with its reason");
        fx = rc::handle(lc, tick(), kNow + kMaxAgeNs + 2);
        expect(!fx.input && !fx.runFailed, "tick: nothing happens once failed");
    }
}

// ---- sessions ----

void sessions() {
    {   // nobody authorized yet
        Lifecycle lc;
        lc.launcher = kLauncher;
        expect(rc::handle(lc, command(1), kNow).reply == ReplyKind::Refused,
               "session: command refused before any authorization");
        expect(rc::handle(lc, force(1, kNow, 50), kNow).reply == ReplyKind::Refused,
               "session: force refused before any authorization");
        expect(lc.run == msg::Run::WaitingForForce && !lc.haveForce,
               "session: refused force starts nothing");
        // An unset session (pid -1) must not match a sender that reports pid -1.
        expect(rc::handle(lc, command(1, -1, 5), kNow).reply == ReplyKind::Refused,
               "session: pid -1 does not match an unset session");
    }
    {   // accept, then the binding to the first connection
        Lifecycle lc = running();
        rc::Effects fx = rc::handle(lc, command(1, kProducer, 5), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.input && fx.input->kind == InputKind::Command,
               "session: first producer connection accepted");
        expect(fx.input && fx.input->seq == 1 && fx.input->gesture == 2 && fx.input->confidence == 30000,
               "session: command fields reach the step input");
        expect(lc.producer.scoid == 5, "session: producer bound to its first connection");
        fx = rc::handle(lc, command(2, kProducer, 6), kNow);
        expect(fx.reply == ReplyKind::Refused && !fx.input,
               "session: second connection from the producer refused");
        fx = rc::handle(lc, command(2, kStranger, 5), kNow);
        expect(fx.reply == ReplyKind::Refused && !fx.input, "session: other pid refused");
        fx = rc::handle(lc, command(2, kForceSrc, 7), kNow);
        expect(fx.reply == ReplyKind::Refused, "session: force source may not send commands");
        fx = rc::handle(lc, command(2, kProducer, 5), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.input.has_value(), "session: bound connection still accepted");

        fx = rc::handle(lc, force(11, kNow, 50, kForceSrc, 8), kNow);
        expect(fx.reply == ReplyKind::Refused && !fx.input && lc.lastSampleSeq == 10,
               "session: second connection from the force source refused, earns no freshness");
        fx = rc::handle(lc, force(11, kNow, 50, kProducer, 5), kNow);
        expect(fx.reply == ReplyKind::Refused, "session: producer may not send force");
        expect(lc.run == msg::Run::Running, "session: refused messages do not end the run");
    }
    {   // an authorized sender's unusable command becomes a Rejected input
        Lifecycle lc = running();
        const rc::Effects fx = rc::handle(lc, command(1, kProducer, 5, sizeof(msg::Command) - 1), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.input && fx.input->kind == InputKind::Rejected,
               "session: wrong-size command from the producer is a Rejected input");
    }
    {   // replace during a run
        Lifecycle lc = running();
        rc::handle(lc, command(1, kProducer, 5), kNow);
        rc::Effects fx = rc::handle(lc, authorize(msg::Role::Producer, kProducer + 1), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.input && fx.input->kind == InputKind::ReplaceSession,
               "session: replacing the producer during a run is a ReplaceSession input");
        expect(lc.producer.pid == kProducer + 1 && lc.producer.scoid == -1,
               "session: replacement starts unbound");
        fx = rc::handle(lc, command(2, kProducer, 5), kNow);
        expect(fx.reply == ReplyKind::Refused && !fx.input, "session: replaced producer refused");
        fx = rc::handle(lc, command(1, kProducer + 1, 9), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.input.has_value(), "session: new producer accepted");
        expect(lc.run == msg::Run::Running, "session: replacement keeps the run");
    }
    {   // replace outside a run: no step input
        Lifecycle lc = authorized();
        const rc::Effects fx = rc::handle(lc, authorize(msg::Role::Producer, kProducer + 1), kNow);
        expect(fx.reply == ReplyKind::Ok && !fx.input, "session: replacing the producer before a run steps nothing");
    }
    {   // re-authorizing the same pid drops the binding, so a new connection may bind
        Lifecycle lc = running();
        rc::handle(lc, command(1, kProducer, 5), kNow);
        rc::handle(lc, authorize(msg::Role::Producer, kProducer), kNow);
        expect(rc::handle(lc, command(1, kProducer, 6), kNow).reply == ReplyKind::Ok,
               "session: re-authorized pid binds its next connection");
        expect(rc::handle(lc, command(2, kProducer, 5), kNow).reply == ReplyKind::Refused,
               "session: the old connection is then refused");
    }
    {   // force source replacement
        Lifecycle lc = running();
        rc::Effects fx = rc::handle(lc, authorize(msg::Role::ForceSource, kForceSrc + 1), kNow);
        expect(fx.reply == ReplyKind::Ok && !fx.input, "session: replacing the force source steps nothing");
        expect(rc::handle(lc, force(11, kNow, 50, kForceSrc, 7), kNow).reply == ReplyKind::Refused,
               "session: replaced force source refused");
        fx = rc::handle(lc, force(11, kNow, 50, kForceSrc + 1, 4), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.input.has_value(), "session: new force source accepted");
    }
    {   // launcher-only requests
        Lifecycle lc = running();
        const Lifecycle before = lc;
        rc::Effects fx = rc::handle(lc, authorize(msg::Role::Producer, kStranger, kStranger), kNow);
        expect(fx.reply == ReplyKind::Refused && !fx.input && lc.producer.pid == before.producer.pid,
               "launcher: authorize from another pid refused");
        fx = rc::handle(lc, authorize(msg::Role::Producer, kProducer, kProducer), kNow);
        expect(fx.reply == ReplyKind::Refused, "launcher: the producer may not authorize");
        fx = rc::handle(lc, launcherRequest(EventKind::Restart, kStranger), kNow);
        expect(fx.reply == ReplyKind::Refused && lc.run == msg::Run::Running,
               "launcher: restart from another pid refused");
        expect(rc::handle(lc, launcherRequest(EventKind::Query, kStranger), kNow).reply == ReplyKind::Refused,
               "launcher: status/quit from another pid refused");
        expect(rc::handle(lc, launcherRequest(EventKind::Query), kNow).reply == ReplyKind::Ok,
               "launcher: status/quit from the launcher allowed");
        fx = rc::handle(lc, authorize(static_cast<msg::Role>(7), kStranger), kNow);
        expect(fx.reply == ReplyKind::Invalid && !fx.input, "launcher: unknown role is invalid");
        expect(lc.producer.pid == before.producer.pid && lc.forceSource.pid == before.forceSource.pid,
               "launcher: unknown role changes no session");
    }
}

// ---- run lifecycle ----

void lifecycle() {
    Lifecycle lc = authorized();
    expect(lc.run == msg::Run::WaitingForForce && lc.runId == 0, "lifecycle: starts waiting, run id 0");

    rc::Effects fx = rc::handle(lc, command(1), kNow);
    expect(fx.reply == ReplyKind::NoRun && !fx.input, "lifecycle: command while waiting answered no-run");

    // WAITING -> RUNNING on the first good sample; any sample number is a first one.
    fx = rc::handle(lc, echoed(force(0, kNow, 50), 1), kNow);
    expect(fx.startRun && fx.input && fx.input->kind == InputKind::Force && fx.input->force == 50,
           "lifecycle: first good sample starts a run and is its first input");
    expect(lc.run == msg::Run::Running && lc.runId == 1 && lc.failReason == msg::FailReason::None,
           "lifecycle: WAITING -> RUNNING, run id 1");

    fx = rc::handle(lc, force(1, kNow + 10, 60), kNow + 10);
    expect(!fx.startRun && fx.input.has_value() && lc.runId == 1, "lifecycle: later samples keep the run");
    expect(rc::handle(lc, command(1), kNow + 10).reply == ReplyKind::Ok, "lifecycle: command during a run ok");

    // RUNNING -> FAILED
    fx = rc::handle(lc, force(2, kNow + 20, p::forceSensorMax + 1), kNow + 20);
    expect(fx.runFailed && lc.run == msg::Run::Failed && lc.failReason == msg::FailReason::ForceRange,
           "lifecycle: RUNNING -> FAILED on a bad sample");

    // FAILED stays FAILED: good samples, bad samples and ticks change nothing.
    const std::uint32_t seqAtFail = lc.lastSampleSeq;
    fx = rc::handle(lc, force(3, kNow + 30, 60), kNow + 30);
    expect(fx.reply == ReplyKind::Ok && !fx.input && !fx.startRun && !fx.runFailed,
           "lifecycle: good sample while failed does nothing");
    expect(lc.run == msg::Run::Failed && lc.failReason == msg::FailReason::ForceRange,
           "lifecycle: FAILED stays FAILED on a good sample, reason kept");
    expect(lc.lastSampleSeq == seqAtFail, "lifecycle: good sample while failed earns no freshness");
    fx = rc::handle(lc, force(3, kNow + 31, 60, kForceSrc, 7, 3), kNow + 31);
    expect(!fx.runFailed && fx.ignoredSample == msg::FailReason::None &&
               lc.failReason == msg::FailReason::ForceRange,
           "lifecycle: bad sample while failed keeps the first reason");
    fx = rc::handle(lc, tick(), kNow + 40);
    expect(!fx.input && lc.run == msg::Run::Failed, "lifecycle: tick while failed does nothing");
    fx = rc::handle(lc, command(2), kNow + 40);
    expect(fx.reply == ReplyKind::NoRun && !fx.input, "lifecycle: command while failed answered no-run");
    fx = rc::handle(lc, authorize(msg::Role::Producer, kProducer + 1), kNow + 40);
    expect(fx.reply == ReplyKind::Ok && !fx.input && lc.run == msg::Run::Failed,
           "lifecycle: replacing the producer while failed steps nothing");
    expect(lc.runId == 1, "lifecycle: run id unchanged while failed");

    // restart -> WAITING, then a fresh sample is needed
    fx = rc::handle(lc, launcherRequest(EventKind::Restart), kNow + 50);
    expect(fx.reply == ReplyKind::Ok && !fx.input && !fx.startRun, "lifecycle: restart steps nothing");
    expect(lc.run == msg::Run::WaitingForForce && lc.failReason == msg::FailReason::None && !lc.haveForce,
           "lifecycle: restart -> WAITING, reason cleared, force forgotten");
    expect(lc.runId == 1, "lifecycle: restart alone does not start a run");
    expect(rc::handle(lc, command(1, kProducer + 1, 5), kNow + 50).reply == ReplyKind::NoRun,
           "lifecycle: command after restart answered no-run until a fresh sample");
    fx = rc::handle(lc, tick(), kNow + 50 + 10 * kMaxAgeNs);
    expect(!fx.input && !fx.runFailed && lc.run == msg::Run::WaitingForForce,
           "lifecycle: tick while waiting after restart does nothing");

    // The sample-number history does not survive a restart.
    const std::uint64_t later = kNow + 60;
    fx = rc::handle(lc, echoed(force(0, later, 70), 2), later);
    expect(fx.startRun && fx.input.has_value() && lc.run == msg::Run::Running && lc.runId == 2,
           "lifecycle: fresh sample after restart starts run 2");

    // Restart from RUNNING also returns to WAITING.
    fx = rc::handle(lc, launcherRequest(EventKind::Restart), later);
    expect(fx.reply == ReplyKind::Ok && lc.run == msg::Run::WaitingForForce && !lc.haveForce,
           "lifecycle: restart during a run -> WAITING");

    // A stale-on-tick failure, then recovery only through restart.
    rc::handle(lc, echoed(force(5, later, 70), 3), later);
    expect(lc.runId == 3, "lifecycle: run 3 started");
    fx = rc::handle(lc, tick(), later + kMaxAgeNs + 1);
    expect(fx.runFailed && lc.failReason == msg::FailReason::ForceStale, "lifecycle: run 3 fails stale on tick");
    fx = rc::handle(lc, force(6, later + kMaxAgeNs + 2, 70), later + kMaxAgeNs + 2);
    expect(lc.run == msg::Run::Failed && !fx.input, "lifecycle: fresh sample does not clear a stale failure");
}

// ---- reset handshake: a run starts only on a sample that echoes the pending run id ----

// A valid sample answered "waiting": nothing starts, nothing is remembered.
void expectWaiting(const Lifecycle& before, const Lifecycle& lc, const rc::Effects& fx,
                   const std::string& name) {
    expect(fx.reply == ReplyKind::Ok && fx.waitingForEcho, name + ": answered waiting");
    expect(!fx.input && !fx.startRun && !fx.runFailed, name + ": no step input, no run start");
    expect(fx.ignoredSample == msg::FailReason::None, name + ": not reported as a bad sample");
    expect(lc.run == msg::Run::WaitingForForce && lc.runId == before.runId &&
               lc.pendingRunId == before.pendingRunId,
           name + ": still waiting for the same pending run");
    expect(lc.haveForce == before.haveForce && lc.lastSampleSeq == before.lastSampleSeq &&
               lc.lastSampleNs == before.lastSampleNs,
           name + ": sample earns no freshness");
}

void resetHandshake() {
    {   // first power-on: pending run 1
        Lifecycle lc = authorized();
        expect(lc.run == msg::Run::WaitingForForce && lc.runId == 0 && lc.pendingRunId == 1,
               "echo: power-on waits with pending run 1");
        Lifecycle before = lc;
        rc::Effects fx = rc::handle(lc, force(1, kNow, 0), kNow);
        expectWaiting(before, lc, fx, "echo: power-on sample without an echo");
        fx = rc::handle(lc, echoed(force(2, kNow, 0), 2), kNow);
        expectWaiting(before, lc, fx, "echo: power-on sample echoing a later run");
        expect(rc::handle(lc, command(1), kNow).reply == ReplyKind::NoRun,
               "echo: commands stay no-run while waiting for the echo");
        fx = rc::handle(lc, tick(), kNow + 10 * kMaxAgeNs);
        expect(!fx.input && !fx.runFailed && lc.run == msg::Run::WaitingForForce,
               "echo: no timeout while waiting for the echo");

        const std::uint64_t t = kNow + 10 * kMaxAgeNs;
        fx = rc::handle(lc, echoed(force(3, t, 7), 1), t);
        expect(fx.startRun && !fx.waitingForEcho && fx.input && fx.input->kind == InputKind::Force &&
                   fx.input->force == 7,
               "echo: power-on sample echoing 1 starts the run and is its first input");
        expect(lc.run == msg::Run::Running && lc.runId == 1 && lc.haveForce && lc.lastSampleSeq == 3,
               "echo: run 1 running, sample remembered");
    }
    {   // restart from a failed run: pending run 2; the old echo cannot start it
        Lifecycle lc = running();
        rc::handle(lc, tick(), kNow + kMaxAgeNs + 1);
        expect(lc.run == msg::Run::Failed, "echo: run 1 failed");
        std::uint64_t t = kNow + kMaxAgeNs + 2;
        rc::Effects fx = rc::handle(lc, echoed(force(11, t, 400), 1), t);
        expect(!fx.waitingForEcho && !fx.input && lc.run == msg::Run::Failed,
               "echo: sample while failed is not a waiting answer");
        rc::handle(lc, launcherRequest(EventKind::Restart), t);
        expect(lc.run == msg::Run::WaitingForForce && lc.runId == 1 && lc.pendingRunId == 2,
               "echo: restart announces pending run 2");

        Lifecycle before = lc;
        ++t;
        fx = rc::handle(lc, echoed(force(12, t, 400), 1), t);
        expectWaiting(before, lc, fx, "echo: gripping sample with the old echo after restart");
        ++t;
        fx = rc::handle(lc, force(13, t, 400), t);
        expectWaiting(before, lc, fx, "echo: sample with echo 0 after restart");
        ++t;
        fx = rc::handle(lc, echoed(force(14, t, 400), 3), t);
        expectWaiting(before, lc, fx, "echo: sample echoing a later run after restart");

        // A sample that fails validation does not start a run even with the right echo.
        fx = rc::handle(lc, echoed(force(15, t + 1, 0), 2), t);
        expect(!fx.startRun && !fx.input && !fx.waitingForEcho &&
                   fx.ignoredSample == msg::FailReason::ForceTimestamp &&
                   lc.run == msg::Run::WaitingForForce && lc.runId == 1,
               "echo: invalid sample with the right echo is ignored, no run");
        fx = rc::handle(lc, echoed(force(15, t, p::forceSensorMax + 1), 2), t);
        expect(!fx.startRun && fx.ignoredSample == msg::FailReason::ForceRange &&
                   lc.run == msg::Run::WaitingForForce,
               "echo: out-of-range sample with the right echo is ignored, no run");

        ++t;
        fx = rc::handle(lc, echoed(force(16, t, 0), 2), t);
        expect(fx.startRun && fx.input && fx.input->force == 0 && lc.run == msg::Run::Running &&
                   lc.runId == 2,
               "echo: sample echoing 2 starts run 2 with its own value");
        // Within a run the echo is not looked at.
        ++t;
        fx = rc::handle(lc, echoed(force(17, t, 5), 9), t);
        expect(!fx.waitingForEcho && fx.input.has_value() && lc.run == msg::Run::Running,
               "echo: not checked during a run");
    }
    {   // restart during a run, and repeated restarts while waiting
        Lifecycle lc = running();
        rc::handle(lc, launcherRequest(EventKind::Restart), kNow);
        expect(lc.pendingRunId == 2, "echo: restart during a run announces pending run 2");
        rc::handle(lc, launcherRequest(EventKind::Restart), kNow);
        rc::handle(lc, launcherRequest(EventKind::Restart), kNow);
        expect(lc.pendingRunId == 2 && lc.runId == 1, "echo: repeated restarts keep the same pending run");
        const Lifecycle before = lc;
        rc::Effects fx = rc::handle(lc, echoed(force(11, kNow, 400), 1), kNow);
        expectWaiting(before, lc, fx, "echo: old echo after restart during a run");
        fx = rc::handle(lc, echoed(force(12, kNow, 0), 2), kNow);
        expect(fx.startRun && lc.runId == 2, "echo: run ids follow the pending id without gaps");
    }
    {   // the echo is taken only from the authorized force source
        Lifecycle lc = authorized();
        const rc::Effects fx = rc::handle(lc, echoed(force(1, kNow, 0, kStranger, 7), 1), kNow);
        expect(fx.reply == ReplyKind::Refused && !fx.startRun && lc.run == msg::Run::WaitingForForce,
               "echo: right echo from another pid refused, no run");
    }
}

}  // namespace

int main() {
    resetHandshake();
    forceValidation();
    tickStaleness();
    sessions();
    lifecycle();
    inputRanges();
    if (failures != 0) {
        printf("run_control_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("run_control_test: %d expectation(s) hold\n", checks);
    return 0;
}
