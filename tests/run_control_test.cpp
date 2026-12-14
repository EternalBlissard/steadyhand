// Host tests for the supervisor's run control (supervisor/run_control.cpp): force
// validation at each boundary, session accept/refuse/replace, the run lifecycle, and the
// number ranges of the step inputs (field widths as static_asserts, commands at the edges),
// and source receipts: every answer of the registration rule and of the admission rule, the
// order of their checks, the age limit, and when the registry is emptied.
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
constexpr std::int32_t kSource = 400;
constexpr std::int32_t kStranger = 999;
constexpr std::uint64_t kReceiptMaxAgeNs = static_cast<std::uint64_t>(p::receiptMaxAgeMs) * 1000000ull;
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

RunEvent receipt(std::uint64_t lastHop, std::uint64_t newestNs, std::int32_t readerPid = kProducer,
                 std::int32_t pid = kSource, std::int32_t scoid = 9,
                 std::size_t len = sizeof(msg::Receipt)) {
    RunEvent e;
    e.kind = EventKind::Receipt;
    e.senderPid = pid;
    e.senderScoid = scoid;
    e.msgLen = len;
    e.receipt.type = msg::kReceipt;
    e.receipt.readerPid = readerPid;
    e.receipt.lastHop = lastHop;
    e.receipt.newestNs = newestNs;
    return e;
}

// A command that cites receipt `id`.
RunEvent citing(std::uint64_t id, std::uint32_t seq, std::int32_t pid = kProducer, std::int32_t scoid = 5,
                std::size_t len = sizeof(msg::Command)) {
    RunEvent e = command(seq, pid, scoid, len);
    e.command.receiptId = id;
    return e;
}

// Launcher known, producer and force source authorized, no run yet. Receipts are not
// required here: the tests of the other rules send commands that cite none.
Lifecycle authorized() {
    Lifecycle lc;
    lc.launcher = kLauncher;
    lc.receiptsRequired = false;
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

// The same run with a source authorized and receipts required, as a supervisor without -u.
Lifecycle runningWithReceipts() {
    Lifecycle lc;
    lc.launcher = kLauncher;
    rc::handle(lc, authorize(msg::Role::Producer, kProducer), kNow);
    rc::handle(lc, authorize(msg::Role::ForceSource, kForceSrc), kNow);
    rc::handle(lc, authorize(msg::Role::Source, kSource), kNow);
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

// ---- source receipts: the registration rule ----

// A registration answered with `want`: no id, nothing stored, the hop mark unchanged.
void expectNotRegistered(const Lifecycle& before, const Lifecycle& lc, const rc::Effects& fx,
                         msg::Registered want, const std::string& name) {
    expect(fx.reply == ReplyKind::Ok && fx.registered == want && fx.receiptId == 0, name + ": answered with the reason, id 0");
    expect(lc.receipts.size() == before.receipts.size() && lc.haveRegisteredHop == before.haveRegisteredHop &&
               lc.lastRegisteredHop == before.lastRegisteredHop,
           name + ": nothing stored, the last registered hop unchanged");
    expect(!fx.input && !fx.startRun && !fx.runFailed && lc.run == before.run, name + ": no step input, run status unchanged");
}

void receiptRegistration() {
    {   // the default: a supervisor requires receipts unless told otherwise
        Lifecycle lc;
        expect(lc.receiptsRequired, "receipts: required by default");
        expect(lc.source.pid == -1 && lc.receipts.size() == 0 && !lc.haveRegisteredHop && !lc.haveCitedHop,
               "receipts: no source, empty registry, no hop marks at the start");
    }
    {   // who may register
        Lifecycle lc = running();   // no source authorized
        lc.receiptsRequired = true;
        expect(rc::handle(lc, receipt(40, kNow), kNow).reply == ReplyKind::Refused,
               "register: refused before a source is authorized");
        expect(rc::handle(lc, receipt(40, kNow, kProducer, -1), kNow).reply == ReplyKind::Refused,
               "register: pid -1 does not match an unset source session");
        rc::handle(lc, authorize(msg::Role::Source, kSource), kNow);
        expect(rc::handle(lc, receipt(40, kNow, kProducer, kStranger), kNow).reply == ReplyKind::Refused,
               "register: refused from a stranger");
        expect(rc::handle(lc, receipt(40, kNow, kProducer, kProducer, 5), kNow).reply == ReplyKind::Refused,
               "register: refused from the producer");
        expect(rc::handle(lc, receipt(40, kNow, kProducer, kForceSrc, 7), kNow).reply == ReplyKind::Refused,
               "register: refused from the force source");
        expect(rc::handle(lc, receipt(40, kNow, kProducer, kLauncher), kNow).reply == ReplyKind::Refused,
               "register: refused from the launcher");
        expect(lc.receipts.size() == 0 && !lc.haveRegisteredHop, "register: refused registrations store nothing");
        // a refusal answers before any other check: this one is malformed, too
        expect(rc::handle(lc, receipt(40, kNow, kProducer, kStranger, 9, 3), kNow).reply == ReplyKind::Refused,
               "register: a stranger's malformed registration is refused, not answered Malformed");

        const rc::Effects fx = rc::handle(lc, receipt(40, kNow), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.registered == msg::Registered::Ok && fx.receiptId == 1,
               "register: the source session gets id 1");
        expect(!fx.input && !fx.startRun && !fx.runFailed, "register: a registration is never a step input");
        expect(lc.receipts.size() == 1 && lc.haveRegisteredHop && lc.lastRegisteredHop == 40,
               "register: stored, the last registered hop is its hop");
        const rc::ReceiptEntry* e = lc.receipts.find(1);
        expect(e != nullptr && e->lastHop == 40 && e->newestNs == kNow && !e->used, "register: the entry as sent, unused");
        expect(lc.lastSampleSeq == 10 && lc.lastSampleNs == kNow && !lc.haveCitedHop,
               "register: no force freshness and no cited hop come from a registration");
        expect(rc::handle(lc, receipt(41, kNow, kProducer, kSource, 10), kNow).reply == ReplyKind::Refused,
               "register: a second connection of the source's process is refused");
        expect(rc::handle(lc, receipt(41, kNow), kNow).receiptId == 2, "register: the next window gets id 2");
    }
    {   // each reason
        const Lifecycle base = runningWithReceipts();
        {
            Lifecycle lc = base;
            rc::Effects fx = rc::handle(lc, receipt(40, kNow, kProducer, kSource, 9, sizeof(msg::Receipt) - 1), kNow);
            expectNotRegistered(base, lc, fx, msg::Registered::Malformed, "register: one byte short");
            fx = rc::handle(lc, receipt(40, kNow, kProducer, kSource, 9, sizeof(msg::Receipt) + 1), kNow);
            expectNotRegistered(base, lc, fx, msg::Registered::Malformed, "register: one byte long");
        }
        {
            Lifecycle lc = base;
            rc::handle(lc, tick(), kNow + kMaxAgeNs + 1);   // the run fails on stale force
            const Lifecycle failed = lc;
            rc::Effects fx = rc::handle(lc, receipt(40, kNow), kNow);
            expectNotRegistered(failed, lc, fx, msg::Registered::NoRun, "register: while FAILED");
            rc::handle(lc, launcherRequest(EventKind::Restart), kNow);
            const Lifecycle waiting = lc;
            fx = rc::handle(lc, receipt(40, kNow), kNow);
            expectNotRegistered(waiting, lc, fx, msg::Registered::NoRun, "register: while waiting for force");
        }
        {
            Lifecycle lc = base;
            rc::Effects fx = rc::handle(lc, receipt(40, kNow, kStranger), kNow);
            expectNotRegistered(base, lc, fx, msg::Registered::NotProducer, "register: a window for another reader");
            fx = rc::handle(lc, receipt(40, kNow, kSource), kNow);
            expectNotRegistered(base, lc, fx, msg::Registered::NotProducer, "register: a window for the source itself");
            // after a replacement the old producer's pid no longer counts
            rc::handle(lc, authorize(msg::Role::Producer, 201), kNow);
            fx = rc::handle(lc, receipt(40, kNow, kProducer), kNow);
            expect(fx.registered == msg::Registered::NotProducer, "register: a window for the replaced producer");
            expect(rc::handle(lc, receipt(40, kNow, 201), kNow).registered == msg::Registered::Ok,
                   "register: a window for the new producer");
        }
        {   // no producer authorized: a reader pid of -1 must not match the unset session
            Lifecycle lc;
            lc.launcher = kLauncher;
            rc::handle(lc, authorize(msg::Role::ForceSource, kForceSrc), kNow);
            rc::handle(lc, authorize(msg::Role::Source, kSource), kNow);
            rc::handle(lc, echoed(force(10, kNow, 50), 1), kNow);
            expect(lc.run == msg::Run::Running &&
                       rc::handle(lc, receipt(40, kNow, -1), kNow).registered == msg::Registered::NotProducer,
                   "register: reader pid -1 does not match an unset producer session");
        }
        {
            Lifecycle lc = base;
            rc::handle(lc, receipt(40, kNow), kNow);
            const Lifecycle one = lc;
            rc::Effects fx = rc::handle(lc, receipt(40, kNow), kNow);
            expectNotRegistered(one, lc, fx, msg::Registered::NotIncreasing, "register: the same hop again");
            fx = rc::handle(lc, receipt(39, kNow), kNow);
            expectNotRegistered(one, lc, fx, msg::Registered::NotIncreasing, "register: an earlier hop");
            fx = rc::handle(lc, receipt(0, kNow), kNow);
            expectNotRegistered(one, lc, fx, msg::Registered::NotIncreasing, "register: hop 0 after hop 40");
            expect(rc::handle(lc, receipt(41, kNow), kNow).registered == msg::Registered::Ok, "register: one hop later is stored");
        }
        {   // the first registration of a source session may carry any hop number, 0 included
            Lifecycle lc = base;
            expect(rc::handle(lc, receipt(0, kNow), kNow).registered == msg::Registered::Ok &&
                       rc::handle(lc, receipt(0, kNow), kNow).registered == msg::Registered::NotIncreasing,
                   "register: hop 0 first is stored, hop 0 again is not");
        }
        {
            Lifecycle lc = base;
            rc::Effects fx = rc::handle(lc, receipt(40, kNow + 1), kNow);
            expectNotRegistered(base, lc, fx, msg::Registered::Future, "register: stamped 1 ns after now");
            // a refused registration does not raise the last registered hop
            expect(rc::handle(lc, receipt(39, kNow), kNow).registered == msg::Registered::Ok,
                   "register: stamped now is stored, and the refused hop 40 left no mark");
            // an old window can be registered; its age is judged when a command cites it
            expect(rc::handle(lc, receipt(41, 0), kNow).registered == msg::Registered::Ok,
                   "register: age is not a reason to refuse a registration");
        }
        {
            Lifecycle lc = base;
            lc.receipts.setNextId(std::numeric_limits<std::uint64_t>::max());
            rc::Effects fx = rc::handle(lc, receipt(40, kNow), kNow);
            expect(fx.registered == msg::Registered::Ok && fx.receiptId == std::numeric_limits<std::uint64_t>::max(),
                   "register: the largest id is handed out");
            const Lifecycle last = lc;
            fx = rc::handle(lc, receipt(41, kNow), kNow);
            expectNotRegistered(last, lc, fx, msg::Registered::Exhausted, "register: after the largest id");
        }
    }
    {   // order of the checks when several fail at once
        Lifecycle lc = runningWithReceipts();
        rc::handle(lc, receipt(40, kNow), kNow);
        lc.receipts.setNextId(0);   // the counter at its end
        const std::size_t bad = sizeof(msg::Receipt) + 4;
        expect(rc::handle(lc, receipt(40, kNow + 1, kStranger), kNow).registered == msg::Registered::NotProducer,
               "register order: not the producer before not increasing, future and exhausted");
        expect(rc::handle(lc, receipt(40, kNow + 1), kNow).registered == msg::Registered::NotIncreasing,
               "register order: not increasing before future and exhausted");
        expect(rc::handle(lc, receipt(41, kNow + 1), kNow).registered == msg::Registered::Future,
               "register order: future before exhausted");
        expect(rc::handle(lc, receipt(41, kNow), kNow).registered == msg::Registered::Exhausted,
               "register order: exhausted last");
        rc::handle(lc, tick(), kNow + kMaxAgeNs + 1);
        expect(lc.run == msg::Run::Failed &&
                   rc::handle(lc, receipt(40, kNow + 1, kStranger), kNow).registered == msg::Registered::NoRun,
               "register order: no run before the reader, the hop, the stamp and the counter");
        expect(rc::handle(lc, receipt(40, kNow + 1, kStranger, kSource, 9, bad), kNow).registered == msg::Registered::Malformed,
               "register order: wrong size before everything but the sender");
    }
    {   // registering is independent of the requirement
        Lifecycle lc = runningWithReceipts();
        lc.receiptsRequired = false;
        expect(rc::handle(lc, receipt(40, kNow), kNow).receiptId == 1, "register: also stored when receipts are not required");
    }
}

// ---- source receipts: the admission rule ----

// A command that was not admitted: the step input Rejected, the run goes on.
void expectRejected(const Lifecycle& lc, const rc::Effects& fx, msg::Admission want, const std::string& name) {
    expect(fx.reply == ReplyKind::Ok && fx.admission == want, name + ": answered with the reason");
    expect(fx.input && fx.input->kind == InputKind::Rejected, name + ": the step input is Rejected");
    expect(lc.run == msg::Run::Running && !fx.runFailed && !fx.startRun, name + ": the run goes on");
}

void expectAdmitted(const rc::Effects& fx, std::uint32_t seq, const std::string& name) {
    expect(fx.reply == ReplyKind::Ok && fx.admission == msg::Admission::Admitted, name + ": admitted");
    expect(fx.input && fx.input->kind == InputKind::Command && fx.input->seq == seq && fx.input->gesture == 2 &&
               fx.input->confidence == 30000,
           name + ": handed to step() as the command it is");
}

void receiptAdmission() {
    const Lifecycle base = runningWithReceipts();
    {   // missing, unknown, admitted, used
        Lifecycle lc = base;
        rc::Effects fx = rc::handle(lc, command(1), kNow);
        expectRejected(lc, fx, msg::Admission::Missing, "admit: no receipt cited");
        fx = rc::handle(lc, citing(1, 2), kNow);
        expectRejected(lc, fx, msg::Admission::Unknown, "admit: an id never registered");
        expect(!lc.haveCitedHop, "admit: missing and unknown leave the cited hop alone");

        const std::uint64_t id = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        fx = rc::handle(lc, citing(id + 1, 3), kNow);
        expectRejected(lc, fx, msg::Admission::Unknown, "admit: the id after the newest one");
        expect(!lc.receipts.find(id)->used, "admit: an unknown id consumes nothing");
        fx = rc::handle(lc, citing(id, 4), kNow);
        expectAdmitted(fx, 4, "admit: a registered, unused, fresh receipt");
        expect(lc.receipts.find(id)->used && lc.haveCitedHop && lc.lastCitedHop == 40,
               "admit: the receipt is used and its hop is the last cited one");
        fx = rc::handle(lc, citing(id, 5), kNow);
        expectRejected(lc, fx, msg::Admission::Used, "admit: the same receipt again");
        fx = rc::handle(lc, citing(id, 6), kNow);
        expectRejected(lc, fx, msg::Admission::Used, "admit: and a third time");
    }
    {   // age: strictly over the limit is expired
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const std::uint64_t b = rc::handle(lc, receipt(41, kNow), kNow).receiptId;
        const std::uint64_t c = rc::handle(lc, receipt(42, kNow + 5), kNow + 5).receiptId;
        // force stays fresh in these tests only because no tick is handled
        rc::Effects fx = rc::handle(lc, citing(a, 1), kNow + kReceiptMaxAgeNs);
        expectAdmitted(fx, 1, "admit: age exactly receiptMaxAgeMs");
        expect(fx.receiptAgeNs == kReceiptMaxAgeNs && fx.receiptsBehind == 2,
               "admit: recorded for the log: the age at the limit, two registrations behind the newest");
        fx = rc::handle(lc, citing(b, 2), kNow + kReceiptMaxAgeNs + 1);
        expectRejected(lc, fx, msg::Admission::Expired, "admit: age 1 ns above receiptMaxAgeMs");
        expect(fx.receiptAgeNs == kReceiptMaxAgeNs + 1 && fx.receiptsBehind == 1,
               "admit: recorded for the log: an expired receipt's age and one registration behind");
        expect(lc.receipts.find(b)->used && lc.lastCitedHop == 41,
               "admit: an expired receipt is consumed and its hop becomes the last cited one");
        fx = rc::handle(lc, citing(b, 3), kNow);
        expectRejected(lc, fx, msg::Admission::Used, "admit: an expired receipt cannot be tried again, however the clock reads");
        expect(fx.receiptAgeNs == 0 && fx.receiptsBehind == 1,
               "admit: recorded for the log: a used receipt has no age, and is still one behind");
        fx = rc::handle(lc, citing(c, 4), kNow + 5);
        expectAdmitted(fx, 4, "admit: age 0");
    }
    {   // a window stamped after now
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        rc::Effects fx = rc::handle(lc, citing(a, 1), kNow - 1);
        expectRejected(lc, fx, msg::Admission::Future, "admit: the window is stamped 1 ns after now");
        expect(lc.receipts.find(a)->used && lc.lastCitedHop == 40, "admit: a future receipt is consumed all the same");
        fx = rc::handle(lc, citing(a, 2), kNow);
        expectRejected(lc, fx, msg::Admission::Used, "admit: and cannot be tried again");
    }
    {   // increasing windows
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const std::uint64_t b = rc::handle(lc, receipt(41, kNow), kNow).receiptId;
        const std::uint64_t c = rc::handle(lc, receipt(42, kNow), kNow).receiptId;
        rc::Effects fx = rc::handle(lc, citing(b, 1), kNow);
        expectAdmitted(fx, 1, "admit: the second window first");
        fx = rc::handle(lc, citing(a, 2), kNow);
        expectRejected(lc, fx, msg::Admission::NotIncreasing, "admit: then the window before it");
        expect(lc.receipts.find(a)->used && lc.lastCitedHop == 41,
               "admit: the earlier receipt is consumed, the last cited hop does not go back");
        fx = rc::handle(lc, citing(a, 3), kNow);
        expectRejected(lc, fx, msg::Admission::Used, "admit: the earlier receipt again");
        fx = rc::handle(lc, citing(c, 4), kNow);
        expectAdmitted(fx, 4, "admit: the next later window");
    }
    {   // order of the checks
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const std::uint64_t b = rc::handle(lc, receipt(41, kNow), kNow).receiptId;
        const std::uint64_t c = rc::handle(lc, receipt(42, kNow), kNow).receiptId;
        const std::uint64_t d = rc::handle(lc, receipt(43, kNow), kNow).receiptId;
        const std::uint64_t late = kNow + kReceiptMaxAgeNs + 1;
        rc::handle(lc, citing(d, 1), kNow);   // hop 43 cited: a, b and c are all earlier windows now
        expect(rc::handle(lc, citing(d, 2), late).admission == msg::Admission::Used,
               "admit order: used before expired");
        expect(rc::handle(lc, citing(d, 3), kNow - 1).admission == msg::Admission::Used,
               "admit order: used before future");
        expect(rc::handle(lc, citing(a, 4), late).admission == msg::Admission::Expired,
               "admit order: expired before not increasing");
        expect(rc::handle(lc, citing(b, 5), kNow - 1).admission == msg::Admission::Future,
               "admit order: future before not increasing");
        expect(rc::handle(lc, citing(c, 6), kNow).admission == msg::Admission::NotIncreasing,
               "admit order: not increasing last");
    }
    {   // an expired receipt still moves the last cited hop: no earlier window after it
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const std::uint64_t b = rc::handle(lc, receipt(41, kNow), kNow).receiptId;
        rc::handle(lc, citing(b, 1), kNow + kReceiptMaxAgeNs + 1);
        const rc::Effects fx = rc::handle(lc, citing(a, 2), kNow);
        expectRejected(lc, fx, msg::Admission::NotIncreasing, "admit: an earlier window after an expired later one");
    }
    {   // eviction
        Lifecycle lc = base;
        for (std::uint64_t i = 0; i <= p::receiptCapacity; ++i) rc::handle(lc, receipt(40 + i, kNow), kNow);
        rc::Effects fx = rc::handle(lc, citing(1, 1), kNow);
        expectRejected(lc, fx, msg::Admission::Unknown, "admit: the oldest receipt after one registration too many");
        expect(fx.receiptAgeNs == 0 && fx.receiptsBehind == 0, "admit: recorded for the log: nothing for a receipt not found");
        fx = rc::handle(lc, citing(2, 2), kNow);
        expectAdmitted(fx, 2, "admit: the second oldest is still held");
        expect(fx.receiptAgeNs == 0 && fx.receiptsBehind == p::receiptCapacity - 1,
               "admit: recorded for the log: the oldest held receipt is capacity - 1 behind");
    }
    {   // only the producer session consumes
        Lifecycle lc = base;
        rc::handle(lc, command(1), kNow);   // binds the producer's connection (and is rejected: no receipt)
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const Lifecycle before = lc;
        expect(rc::handle(lc, citing(a, 2, kStranger, 6), kNow).reply == ReplyKind::Refused,
               "admit: a stranger citing a valid receipt is refused");
        expect(rc::handle(lc, citing(a, 2, kProducer, 6), kNow).reply == ReplyKind::Refused,
               "admit: a second connection of the producer's process citing it is refused");
        expect(rc::handle(lc, citing(a, 2, kSource, 9), kNow).reply == ReplyKind::Refused,
               "admit: the source citing its own receipt is refused");
        expect(!lc.receipts.find(a)->used && lc.haveCitedHop == before.haveCitedHop,
               "admit: refused senders consume nothing and move no mark");
        const rc::Effects fx = rc::handle(lc, citing(a, 2), kNow);
        expectAdmitted(fx, 2, "admit: the producer can still use it");
    }
    {   // a wrong-length command and a command without a run consume nothing
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        rc::Effects fx = rc::handle(lc, citing(a, 1, kProducer, 5, sizeof(msg::Command) - 1), kNow);
        expect(fx.reply == ReplyKind::Ok && fx.admission == msg::Admission::NotChecked && fx.input &&
                   fx.input->kind == InputKind::Rejected,
               "admit: a short command is Rejected as before, the receipt is not looked at");
        expect(!lc.receipts.find(a)->used && !lc.haveCitedHop, "admit: a short command consumes nothing");
        rc::handle(lc, tick(), kNow + kMaxAgeNs + 1);
        fx = rc::handle(lc, citing(a, 2), kNow);
        expect(lc.run == msg::Run::Failed && fx.reply == ReplyKind::NoRun && !fx.input &&
                   fx.admission == msg::Admission::NotChecked,
               "admit: no run, no admission check, no step input");
        expect(!lc.receipts.find(a)->used && !lc.haveCitedHop, "admit: a command without a run consumes nothing");
    }
    {   // consumed even when step() will reject the command for its own reasons
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        RunEvent low = citing(a, 1);
        low.command.confidence = 0;
        low.command.gesture = kU32Max;
        rc::Effects fx = rc::handle(lc, low, kNow);
        expect(fx.admission == msg::Admission::Admitted && fx.input && fx.input->kind == InputKind::Command &&
                   fx.input->confidence == 0 && fx.input->gesture == kU32Max,
               "admit: a low-confidence command with a good receipt reaches step() as a command");
        expect(lc.receipts.find(a)->used, "admit: and has consumed its receipt");
        fx = rc::handle(lc, citing(a, 2), kNow);
        expectRejected(lc, fx, msg::Admission::Used, "admit: a good command cannot reuse that receipt");
    }
    {   // not required: the id is not looked at
        Lifecycle lc = base;
        lc.receiptsRequired = false;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        rc::Effects fx = rc::handle(lc, command(1), kNow);
        expect(fx.admission == msg::Admission::NotChecked && fx.input && fx.input->kind == InputKind::Command,
               "not required: a command citing nothing is a command");
        fx = rc::handle(lc, citing(999, 2), kNow);
        expect(fx.admission == msg::Admission::NotChecked && fx.input && fx.input->kind == InputKind::Command,
               "not required: a command citing an unknown id is a command");
        fx = rc::handle(lc, citing(a, 3), kNow);
        expect(fx.admission == msg::Admission::NotChecked && fx.input && fx.input->kind == InputKind::Command &&
                   !lc.receipts.find(a)->used && !lc.haveCitedHop,
               "not required: a cited receipt is neither checked nor consumed");
    }
}

// ---- source receipts: when the registry is emptied and when the hop marks restart ----

void receiptEmptying() {
    const Lifecycle base = runningWithReceipts();
    {   // restart request, then the next run
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const std::uint64_t b = rc::handle(lc, receipt(41, kNow), kNow).receiptId;
        rc::handle(lc, citing(a, 1), kNow);
        rc::handle(lc, launcherRequest(EventKind::Restart), kNow);
        expect(lc.receipts.size() == 0, "emptied: at a restart request");
        expect(lc.haveRegisteredHop && lc.lastRegisteredHop == 41 && lc.haveCitedHop && lc.lastCitedHop == 40,
               "emptied: a restart keeps both hop marks");
        rc::handle(lc, echoed(force(11, kNow, 50), 2), kNow);
        expect(lc.run == msg::Run::Running && lc.runId == 2, "emptied: run 2 started");
        rc::Effects fx = rc::handle(lc, citing(b, 1), kNow);
        expectRejected(lc, fx, msg::Admission::Unknown, "emptied: an unused receipt of run 1 cited in run 2");
        fx = rc::handle(lc, citing(a, 2), kNow);
        expectRejected(lc, fx, msg::Admission::Unknown, "emptied: a used receipt of run 1 cited in run 2");
        expect(rc::handle(lc, receipt(41, kNow), kNow).registered == msg::Registered::NotIncreasing,
               "emptied: the source's hop numbers go on across the restart");
        const rc::Effects reg = rc::handle(lc, receipt(42, kNow), kNow);
        expect(reg.registered == msg::Registered::Ok && reg.receiptId == b + 1, "emptied: ids go on, none is reused");
        fx = rc::handle(lc, citing(reg.receiptId, 3), kNow);
        expectAdmitted(fx, 3, "emptied: a receipt of run 2 admits a command in run 2");
    }
    {   // run start empties whatever is held
        Lifecycle lc;
        lc.launcher = kLauncher;
        rc::handle(lc, authorize(msg::Role::ForceSource, kForceSrc), kNow);
        lc.receipts.add(40, kNow);   // cannot get there through a registration: none is stored without a run
        rc::handle(lc, force(9, kNow, 50), kNow);   // answered waiting
        expect(lc.receipts.size() == 1, "emptied: a sample answered waiting empties nothing");
        rc::handle(lc, echoed(force(10, kNow, 50), 1), kNow);
        expect(lc.run == msg::Run::Running && lc.receipts.size() == 0, "emptied: at a run start");
    }
    {   // a new producer session
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const std::uint64_t b = rc::handle(lc, receipt(41, kNow), kNow).receiptId;
        rc::handle(lc, citing(a, 1), kNow);
        const rc::Effects rep = rc::handle(lc, authorize(msg::Role::Producer, 201), kNow);
        expect(rep.input && rep.input->kind == InputKind::ReplaceSession && lc.receipts.size() == 0,
               "emptied: at an authorize of a producer, with the session replacement as before");
        expect(lc.haveRegisteredHop && lc.lastRegisteredHop == 41 && lc.haveCitedHop && lc.lastCitedHop == 40,
               "emptied: a new producer keeps both hop marks");
        const rc::Effects fx = rc::handle(lc, citing(b, 1, 201, 6), kNow);
        expectRejected(lc, fx, msg::Admission::Unknown, "emptied: the new producer citing a receipt registered for the old one");
        // the same producer authorized again is a new session too
        rc::handle(lc, receipt(42, kNow, 201), kNow);
        rc::handle(lc, authorize(msg::Role::Producer, 201), kNow);
        expect(lc.receipts.size() == 0, "emptied: also when the same pid is authorized again");
    }
    {   // a new source session: registry and both marks
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        const std::uint64_t b = rc::handle(lc, receipt(41, kNow), kNow).receiptId;
        rc::handle(lc, citing(b, 1), kNow);
        const rc::Effects au = rc::handle(lc, authorize(msg::Role::Source, 401), kNow);
        expect(au.reply == ReplyKind::Ok && !au.input, "source: authorizing one is no step input");
        expect(lc.source.pid == 401 && lc.source.scoid == -1, "source: the new session is unbound");
        expect(lc.receipts.size() == 0 && !lc.haveRegisteredHop && !lc.haveCitedHop,
               "emptied: at an authorize of a source, and both hop marks restart");
        expect(lc.run == msg::Run::Running && lc.producer.pid == kProducer && lc.forceSource.pid == kForceSrc,
               "source: run and the other sessions are untouched");
        rc::Effects fx = rc::handle(lc, citing(a, 2), kNow);
        expectRejected(lc, fx, msg::Admission::Unknown, "emptied: a receipt of the old source session");
        expect(rc::handle(lc, receipt(42, kNow), kNow).reply == ReplyKind::Refused,
               "source: the old source's process is refused");
        const rc::Effects reg = rc::handle(lc, receipt(1, kNow, kProducer, 401, 12), kNow);
        expect(reg.registered == msg::Registered::Ok && reg.receiptId == b + 1,
               "source: the new session's hop numbers start anew, the ids do not");
        fx = rc::handle(lc, citing(reg.receiptId, 3), kNow);
        expectAdmitted(fx, 3, "source: hop 1 of the new session is admitted after hop 41 of the old one");
    }
    {   // only the launcher names a source
        Lifecycle lc = base;
        const std::uint64_t a = rc::handle(lc, receipt(40, kNow), kNow).receiptId;
        expect(rc::handle(lc, authorize(msg::Role::Source, kStranger, kStranger), kNow).reply == ReplyKind::Refused &&
                   rc::handle(lc, authorize(msg::Role::Source, kSource, kSource), kNow).reply == ReplyKind::Refused,
               "source: an authorize from a stranger or from the source itself is refused");
        expect(lc.source.pid == kSource && lc.receipts.find(a) != nullptr, "source: and changes nothing");
    }
}

// ---- one process in both roles: the scripted fixture of the target scenario `receipts` ----
//
// The fixture registers a window and cites it over one connection. This shows the rules'
// answers for such a sender; it does not show that source and producer are independent.
void bothRoles() {
    Lifecycle lc;
    lc.launcher = kLauncher;
    rc::handle(lc, authorize(msg::Role::Producer, kProducer), kNow);
    rc::handle(lc, authorize(msg::Role::ForceSource, kForceSrc), kNow);
    rc::handle(lc, authorize(msg::Role::Source, kProducer), kNow);
    rc::handle(lc, echoed(force(10, kNow, 50), 1), kNow);
    expect(lc.producer.pid == kProducer && lc.source.pid == kProducer, "both roles: one pid is named in both");

    // The registration comes first, so it is the message that binds the connection.
    rc::Effects reg = rc::handle(lc, receipt(40, kNow, kProducer, kProducer, 5), kNow);
    expect(reg.reply == ReplyKind::Ok && reg.registered == msg::Registered::Ok && reg.receiptId != 0 && !reg.input,
           "both roles: the registration is stored");
    rc::Effects fx = rc::handle(lc, citing(reg.receiptId, 1), kNow);
    expectAdmitted(fx, 1, "both roles: the command citing it over the same connection");
    expect(lc.producer.scoid == 5 && lc.source.scoid == 5, "both roles: both sessions are that one connection");

    reg = rc::handle(lc, receipt(41, kNow, kProducer, kProducer, 5), kNow);
    fx = rc::handle(lc, citing(reg.receiptId, 2), kNow);
    expectAdmitted(fx, 2, "both roles: a second registration and command");
    fx = rc::handle(lc, citing(reg.receiptId, 3), kNow);
    expectRejected(lc, fx, msg::Admission::Used, "both roles: the same receipt again");

    // A second connection of the same process is refused in either role.
    expect(rc::handle(lc, receipt(42, kNow, kProducer, kProducer, 6), kNow).reply == ReplyKind::Refused &&
               rc::handle(lc, citing(reg.receiptId, 4, kProducer, 6), kNow).reply == ReplyKind::Refused,
           "both roles: a second connection of that process is refused for both messages");
}

}  // namespace

int main() {
    bothRoles();
    receiptRegistration();
    receiptAdmission();
    receiptEmptying();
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
