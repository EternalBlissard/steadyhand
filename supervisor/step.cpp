// C++ twin of lean/Steadyhand/Step.lean. Function names follow the Lean model so the
// two can be read side by side.
#include "step.h"

#include <algorithm>

#include "../common/params.h"

namespace steadyhand {

namespace p = params;

namespace {

constexpr std::uint32_t kRestGesture = 0;
constexpr Joints kRestPose{0, 0, 0, 0, 0};

// PROVISIONAL pose table; the simulator owns the real one. Must match `pose` in Lean.
Joints pose(std::uint32_t gesture) {
    switch (gesture) {
        case 1: return {100, 100, 100, 100, 100};
        case 2: return {900, 900, 900, 900, 900};
        case 3: return {700, 700, 100, 100, 100};
        case 4: return {800, 100, 900, 900, 900};
        case 5: return {800, 600, 900, 900, 900};
        default: return kRestPose;
    }
}

std::uint32_t satSucc(std::uint32_t n) { return n < p::counterMax ? n + 1 : p::counterMax; }

std::uint32_t approach(std::uint32_t cur, std::uint32_t goal, std::uint32_t rate) {
    if (cur < goal) return std::min(goal, cur + rate);
    return std::max(goal, cur > rate ? cur - rate : 0u);  // natural-number subtraction
}

Joints approach(const Joints& cur, const Joints& goal, std::uint32_t rate) {
    return {approach(cur.thumb, goal.thumb, rate), approach(cur.index, goal.index, rate),
            approach(cur.middle, goal.middle, rate), approach(cur.ring, goal.ring, rate),
            approach(cur.little, goal.little, rate)};
}

bool holding(const State& s) { return p::holdThreshold < s.lastForce; }

std::uint32_t limitFor(Mode mode, Origin origin) {
    switch (mode) {
        case Mode::Active: return p::forceCap;
        case Mode::HoldSafe: return p::holdForce;
        case Mode::RelaxSafe: return 0;
        case Mode::Recovering: return origin == Origin::Hold ? p::holdForce : 0;
    }
    return 0;
}

Joints advanceJoints(const State& s) {
    const bool relaxing = s.mode == Mode::RelaxSafe ||
                          (s.mode == Mode::Recovering && s.origin == Origin::Relax);
    if (s.mode == Mode::Active) return approach(s.joints, pose(s.target), p::maxJointRate);
    if (relaxing) return approach(s.joints, kRestPose, p::relaxJointRate);
    return s.joints;  // HoldSafe, or Recovering from a hold: frozen
}

bool validCommand(const State& s, const Input& in) {
    return in.gesture < p::nGestures && (!s.hasLastSeq || s.lastSeq < in.seq) &&
           p::confFloor <= in.confidence;
}

State clearPending(State s) {
    s.hasPending = false;
    s.pendingTarget = 0;
    s.releaseStreak = 0;
    return s;
}

State toHold(State s) {
    s = clearPending(s);
    s.mode = Mode::HoldSafe;
    s.origin = Origin::Hold;
    s.validStreak = 0;
    s.holdTicks = 0;
    return s;
}

State toRelax(State s) {
    s = clearPending(s);
    s.mode = Mode::RelaxSafe;
    s.origin = Origin::Relax;
    s.validStreak = 0;
    s.holdTicks = 0;
    s.target = kRestGesture;
    return s;
}

struct Transition {
    State state;
    Reply reply = Reply::None;
    Event event = Event::None;
};

Transition toFallback(const State& s) {
    if (holding(s)) return {toHold(s), Reply::None, Event::EnteredHold};
    return {toRelax(s), Reply::None, Event::EnteredRelax};
}

State backToOrigin(State s) {
    s.mode = s.origin == Origin::Hold ? Mode::HoldSafe : Mode::RelaxSafe;
    s.validStreak = 0;
    return s;
}

State heldTick(State s) {
    s.holdTicks = satSucc(s.holdTicks);
    return s;
}

// `s` already has its command age advanced. Strict limits; hold timeout comes first.
Transition tickModes(const State& s) {
    switch (s.mode) {
        case Mode::Active:
            if (p::deadlineTicks < s.ticksSinceValid) return toFallback(s);
            return {s};
        case Mode::HoldSafe: {
            const State h = heldTick(s);
            if (p::holdTimeout < h.holdTicks) return {toRelax(h), Reply::None, Event::HoldTimeout};
            return {h};
        }
        case Mode::RelaxSafe:
            return {s};
        case Mode::Recovering:
            if (s.origin == Origin::Hold) {
                const State h = heldTick(s);
                if (p::holdTimeout < h.holdTicks) {
                    return {toRelax(h), Reply::None, Event::HoldTimeout};
                }
                if (p::deadlineTicks < s.ticksSinceValid) {
                    return {backToOrigin(h), Reply::None, Event::RecoveryFailed};
                }
                return {h};
            }
            if (p::deadlineTicks < s.ticksSinceValid) {
                return {backToOrigin(s), Reply::None, Event::RecoveryFailed};
            }
            return {s};
    }
    return {s};
}

Transition stepTick(State s) {
    s.ticksSinceValid = satSucc(s.ticksSinceValid);
    Transition t = tickModes(s);
    t.state.joints = advanceJoints(t.state);
    return t;
}

std::uint32_t candidateCount(const State& s, std::uint32_t gesture) {
    return (s.hasPending && s.pendingTarget == gesture) ? satSucc(s.releaseStreak) : 1;
}

Transition stepActiveCommand(const State& s, std::uint32_t gesture) {
    if (gesture == s.target) return {clearPending(s), Reply::Accepted, Event::None};
    if (holding(s)) {
        const std::uint32_t n = candidateCount(s, gesture);
        if (p::releaseStreak <= n) {
            State r = clearPending(s);
            r.target = gesture;
            return {r, Reply::Accepted, Event::TargetChanged};
        }
        State r = s;
        r.hasPending = true;
        r.pendingTarget = gesture;
        r.releaseStreak = n;
        return {r, Reply::Pending, Event::None};
    }
    State r = clearPending(s);
    r.target = gesture;
    return {r, Reply::Accepted, Event::TargetChanged};
}

std::uint32_t recoverThreshold(const State& s) { return s.startup ? p::startupN : p::recoverN; }

Transition stepRecoveryCommand(const State& s, Origin origin, std::uint32_t streak) {
    if (recoverThreshold(s) <= streak) {
        State r = clearPending(s);
        r.mode = Mode::Active;
        r.origin = origin;
        r.validStreak = 0;
        r.startup = false;
        return {r, Reply::Accepted, Event::Recovered};
    }
    State r = s;
    r.mode = Mode::Recovering;
    r.origin = origin;
    r.validStreak = streak;
    return {r, Reply::Accepted, streak == 1 ? Event::RecoveryStarted : Event::None};
}

Transition stepValid(const State& s, std::uint32_t gesture) {
    switch (s.mode) {
        case Mode::Active: return stepActiveCommand(s, gesture);
        case Mode::HoldSafe: return stepRecoveryCommand(s, Origin::Hold, 1);
        case Mode::RelaxSafe: return stepRecoveryCommand(s, Origin::Relax, 1);
        case Mode::Recovering: return stepRecoveryCommand(s, s.origin, satSucc(s.validStreak));
    }
    return {s};
}

Transition stepRejected(const State& s) {
    switch (s.mode) {
        case Mode::Active: return {clearPending(s), Reply::Rejected, Event::CommandRejected};
        case Mode::Recovering: return {backToOrigin(s), Reply::Rejected, Event::RecoveryFailed};
        case Mode::HoldSafe:
        case Mode::RelaxSafe: return {s, Reply::Rejected, Event::CommandRejected};
    }
    return {s};
}

State noteSeq(State s, std::uint32_t seq) {
    if (!s.hasLastSeq || s.lastSeq < seq) {
        s.hasLastSeq = true;
        s.lastSeq = seq;
    }
    return s;
}

Transition stepCommand(const State& s, const Input& in) {
    if (validCommand(s, in)) {
        State v = s;
        v.hasLastSeq = true;
        v.lastSeq = in.seq;
        v.ticksSinceValid = 0;
        return stepValid(v, in.gesture);
    }
    return stepRejected(noteSeq(s, in.seq));
}

State stepForce(State s, std::uint32_t value) {
    if (s.mode == Mode::Active && !(p::holdThreshold < value)) s = clearPending(s);
    s.lastForce = value;
    return s;
}

State resetSession(State s) {
    s = clearPending(s);
    s.hasLastSeq = false;
    s.lastSeq = 0;
    s.validStreak = 0;
    return s;
}

State stepReplace(const State& s) {
    const State r = resetSession(s);
    switch (s.mode) {
        case Mode::Active: return toFallback(r).state;
        case Mode::Recovering: return backToOrigin(r);
        case Mode::HoldSafe:
        case Mode::RelaxSafe: return r;
    }
    return r;
}

StepResult finish(const State& s, Reply reply, Event event) {
    return {s, {s.joints, limitFor(s.mode, s.origin), reply, event}};
}

}  // namespace

State initialState() {
    State s{};
    s.mode = Mode::RelaxSafe;
    s.origin = Origin::Relax;
    s.target = kRestGesture;
    s.joints = kRestPose;
    s.startup = true;
    return s;
}

StepResult step(const State& s, const Input& in) {
    switch (in.kind) {
        case InputKind::Tick: {
            const Transition t = stepTick(s);
            return finish(t.state, Reply::None, t.event);
        }
        case InputKind::Command: {
            const Transition t = stepCommand(s, in);
            return finish(t.state, t.reply, t.event);
        }
        case InputKind::Rejected: {
            const Transition t = stepRejected(s);
            return finish(t.state, t.reply, t.event);
        }
        case InputKind::Force:
            return finish(stepForce(s, in.force), Reply::None, Event::None);
        case InputKind::ReplaceSession:
            return finish(stepReplace(s), Reply::None, Event::SessionReplaced);
    }
    return finish(s, Reply::None, Event::None);
}

}  // namespace steadyhand
