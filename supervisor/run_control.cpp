// Run control: see run_control.h.
#include "run_control.h"

#include "../common/params.h"

namespace steadyhand::rc {

namespace p = steadyhand::params;

namespace {

constexpr std::uint64_t kForceMaxAgeNs = static_cast<std::uint64_t>(p::forceMaxAgeMs) * 1000000ull;
constexpr std::uint64_t kReceiptMaxAgeNs = static_cast<std::uint64_t>(p::receiptMaxAgeMs) * 1000000ull;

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

// Admission rule. Called only for a well-formed command of the producer session during a
// run. A receipt that is found unused is consumed by this one attempt whatever the later
// checks and step() say, and the last cited hop is raised to its window, so a receipt
// that turns out expired or out of order cannot be tried again and cannot be followed by
// an earlier window.
//
// fx.receiptAgeNs and fx.receiptsBehind are written for the measurement lines only; no
// branch here or anywhere else reads them.
msg::Admission admit(Lifecycle& lc, Effects& fx, std::uint64_t receiptId, std::uint64_t now) {
    if (receiptId == 0) return msg::Admission::Missing;
    ReceiptEntry* const entry = lc.receipts.find(receiptId);
    if (entry == nullptr) return msg::Admission::Unknown;
    fx.receiptsBehind = lc.receipts.newestId() - entry->id;
    if (entry->used) return msg::Admission::Used;

    entry->used = true;
    const bool later = !lc.haveCitedHop || entry->lastHop > lc.lastCitedHop;
    if (later) {
        lc.haveCitedHop = true;
        lc.lastCitedHop = entry->lastHop;
    }
    if (entry->newestNs > now) return msg::Admission::Future;
    fx.receiptAgeNs = now - entry->newestNs;
    if (now - entry->newestNs > kReceiptMaxAgeNs) return msg::Admission::Expired;
    if (!later) return msg::Admission::NotIncreasing;
    return msg::Admission::Admitted;
}

void onCommand(Lifecycle& lc, Effects& fx, const RunEvent& ev, std::uint64_t now) {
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
    in.kind = InputKind::Rejected;  // authorized sender, unusable message or no admission
    if (ev.msgLen == sizeof m) {
        if (lc.receiptsRequired) fx.admission = admit(lc, fx, m.receiptId, now);
        if (fx.admission == msg::Admission::NotChecked || fx.admission == msg::Admission::Admitted) {
            in.kind = InputKind::Command;
            in.seq = m.seq;
            in.gesture = m.gesture;
            in.confidence = m.confidence;
        }
    }
    fx.input = in;
}

// Registration rule. The checks run in this order and the first failure answers. Nothing
// here is a step() input, and nothing refreshes a command's age or a streak.
void onReceipt(Lifecycle& lc, Effects& fx, const RunEvent& ev, std::uint64_t now) {
    if (!fromSession(lc.source, ev)) {
        fx.reply = ReplyKind::Refused;
        return;
    }
    const msg::Receipt& m = ev.receipt;
    if (ev.msgLen != sizeof m) {
        fx.registered = msg::Registered::Malformed;
    } else if (lc.run != msg::Run::Running) {
        fx.registered = msg::Registered::NoRun;
    } else if (lc.producer.pid == -1 || m.readerPid != lc.producer.pid) {
        fx.registered = msg::Registered::NotProducer;
    } else if (lc.haveRegisteredHop && m.lastHop <= lc.lastRegisteredHop) {
        fx.registered = msg::Registered::NotIncreasing;
    } else if (m.newestNs > now) {
        fx.registered = msg::Registered::Future;
    } else if (lc.receipts.exhausted()) {
        fx.registered = msg::Registered::Exhausted;
    } else {
        fx.receiptId = lc.receipts.add(m.lastHop, m.newestNs);
        lc.haveRegisteredHop = true;
        lc.lastRegisteredHop = m.lastHop;
    }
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
            lc.receipts.clear();  // receipts of an earlier run are deleted, not compared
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
        lc.receipts.clear();  // registered for the session that ends here
        if (lc.run == msg::Run::Running) {
            Input in{};
            in.kind = InputKind::ReplaceSession;
            fx.input = in;
        }
    } else if (m.role == msg::Role::ForceSource) {
        lc.forceSource = Session{m.pid, -1};
    } else if (m.role == msg::Role::Source) {
        // A new source session: its hop numbers start anew, so both marks do too.
        lc.source = Session{m.pid, -1};
        lc.receipts.clear();
        lc.haveRegisteredHop = false;
        lc.lastRegisteredHop = 0;
        lc.haveCitedHop = false;
        lc.lastCitedHop = 0;
    } else {
        fx.reply = ReplyKind::Invalid;
    }
}

void onRestart(Lifecycle& lc) {
    lc.run = msg::Run::WaitingForForce;
    lc.failReason = msg::FailReason::None;
    lc.haveForce = false;
    lc.pendingRunId = lc.runId + 1;
    lc.receipts.clear();
}

}  // namespace

Effects handle(Lifecycle& lc, const RunEvent& ev, std::uint64_t nowNs) {
    Effects fx;
    switch (ev.kind) {
        case EventKind::Tick:
            onTick(lc, fx, nowNs);
            break;
        case EventKind::Command:
            onCommand(lc, fx, ev, nowNs);
            break;
        case EventKind::Receipt:
            onReceipt(lc, fx, ev, nowNs);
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
