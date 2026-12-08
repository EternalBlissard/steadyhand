// Run control: see run_control.h.
#include "run_control.h"

#include "../common/params.h"

namespace steadyhand::rc {

namespace p = steadyhand::params;

namespace {

constexpr std::uint64_t kForceMaxAgeNs = static_cast<std::uint64_t>(p::forceMaxAgeMs) * 1000000ull;

void fail(Lifecycle& lc, Effects& fx, msg::FailReason reason) {
    if (lc.run != msg::Run::Running) return;
    lc.run = msg::Run::Failed;
    lc.failReason = reason;
    fx.runFailed = true;
}

// Identity check. A session is the first connection the named process uses; a second
// connection from the same process is refused.
bool fromSession(Session& session, const RunEvent& ev) {
    if (session.pid == -1 || ev.senderPid != session.pid) return false;
    if (session.scoid == -1) session.scoid = ev.senderScoid;
    return ev.senderScoid == session.scoid;
}

void onTick(Lifecycle& lc, Effects& fx, std::uint64_t now) {
    if (lc.run != msg::Run::Running) return;
    if (now - lc.lastSampleNs > kForceMaxAgeNs) {
        fail(lc, fx, msg::FailReason::ForceStale);
        return;
    }
    Input in{};
    in.kind = InputKind::Tick;
    fx.input = in;
}

void onCommand(Lifecycle& lc, Effects& fx, const RunEvent& ev) {
    if (!fromSession(lc.producer, ev)) {
        fx.reply = ReplyKind::Refused;
        return;
    }
    if (lc.run != msg::Run::Running) {
        fx.reply = ReplyKind::NoRun;
        return;
    }
    const msg::Command& m = ev.command;
    Input in{};
    if (ev.msgLen == sizeof m) {
        in.kind = InputKind::Command;
        in.seq = m.seq;
        in.gesture = m.gesture;
        in.confidence = m.confidence;
    } else {
        in.kind = InputKind::Rejected;  // authorized sender, unusable message
    }
    fx.input = in;
}

void onForce(Lifecycle& lc, Effects& fx, const RunEvent& ev, std::uint64_t now) {
    if (!fromSession(lc.forceSource, ev)) {
        fx.reply = ReplyKind::Refused;
        return;
    }
    const msg::Force& m = ev.force;
    msg::FailReason bad = msg::FailReason::None;
    if (ev.msgLen != sizeof m) {
        bad = msg::FailReason::ForceMalformed;
    } else if (lc.haveForce && m.sampleSeq <= lc.lastSampleSeq) {
        bad = msg::FailReason::ForceOrder;
    } else if (m.timestampNs > now) {
        bad = msg::FailReason::ForceTimestamp;
    } else if (now - m.timestampNs > kForceMaxAgeNs) {
        bad = msg::FailReason::ForceStale;
    } else if (m.value > p::forceSensorMax) {
        bad = msg::FailReason::ForceRange;
    }

    if (bad != msg::FailReason::None) {
        // An unusable sample never refreshes validity. During a run it ends the run;
        // before a run it simply does not start one.
        if (lc.run == msg::Run::Running) fail(lc, fx, bad);
        else if (lc.run == msg::Run::WaitingForForce) fx.ignoredSample = bad;
    } else if (lc.run == msg::Run::WaitingForForce && m.runEcho != lc.pendingRunId) {
        // Taken before the source reset for the pending run (or by a source that never
        // resets): not a model input, and it leaves no trace in the lifecycle.
        fx.waitingForEcho = true;
    } else if (lc.run != msg::Run::Failed) {
        lc.haveForce = true;
        lc.lastSampleSeq = m.sampleSeq;
        lc.lastSampleNs = m.timestampNs;
        if (lc.run == msg::Run::WaitingForForce) {
            lc.run = msg::Run::Running;
            lc.failReason = msg::FailReason::None;
            lc.runId = lc.pendingRunId;
            fx.startRun = true;
        }
        Input in{};
        in.kind = InputKind::Force;
        in.force = m.value;
        fx.input = in;
    }
}

void onAuthorize(Lifecycle& lc, Effects& fx, const RunEvent& ev) {
    const msg::Authorize& m = ev.authorize;
    if (m.role == msg::Role::Producer) {
        lc.producer = Session{m.pid, -1};
        if (lc.run == msg::Run::Running) {
            Input in{};
            in.kind = InputKind::ReplaceSession;
            fx.input = in;
        }
    } else if (m.role == msg::Role::ForceSource) {
        lc.forceSource = Session{m.pid, -1};
    } else {
        fx.reply = ReplyKind::Invalid;
    }
}

void onRestart(Lifecycle& lc) {
    lc.run = msg::Run::WaitingForForce;
    lc.failReason = msg::FailReason::None;
    lc.haveForce = false;
    lc.pendingRunId = lc.runId + 1;
}

}  // namespace

Effects handle(Lifecycle& lc, const RunEvent& ev, std::uint64_t nowNs) {
    Effects fx;
    switch (ev.kind) {
        case EventKind::Tick:
            onTick(lc, fx, nowNs);
            break;
        case EventKind::Command:
            onCommand(lc, fx, ev);
            break;
        case EventKind::Force:
            onForce(lc, fx, ev, nowNs);
            break;
        case EventKind::Authorize:
        case EventKind::Restart:
        case EventKind::Query:
            // Launcher-only requests. The launcher is the supervisor's parent; the kernel
            // reports the sender's pid, the message cannot claim it.
            if (ev.senderPid != lc.launcher) {
                fx.reply = ReplyKind::Refused;
            } else if (ev.kind == EventKind::Authorize) {
                onAuthorize(lc, fx, ev);
            } else if (ev.kind == EventKind::Restart) {
                onRestart(lc);
            }
            break;
    }
    return fx;
}

}  // namespace steadyhand::rc
