// Differential test: replay traces produced by the Lean model (`lake exe tracegen`)
// through the C++ twin and compare the full state and output after every step.
//
//   trace_replay < trace.txt
//
// Exits 1 at the first mismatch, printing the line number and both values. Exits 1 with
// the line number as well when a line holds a number no 32-bit field can represent (above
// 2^32 - 1, below -1, or -1 where the format has no "none"). On success
// prints the number of steps and which events, mode changes and inputs the traces
// exercised: every event, every expected mode change, each of the five input kinds, and
// each input kind in each of the four modes (the mode before the step, 20 pairs).
// A missing event, mode change, input kind or pair is reported and also fails the run, so
// a trace file that stops covering one cannot pass silently. Which lines and branches of
// step.cpp the traces run is measured separately (`make coverage`). One branch outcome is
// counted here because that measurement cannot see it: a tick that finds the command age
// already at counterMax, where the saturating successor of step.cpp keeps the number as it
// is (g++ compiles that conditional without a branch, so gcov has no record of it).
#include <array>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>

#include "../common/params.h"
#include "../supervisor/step.h"

using namespace steadyhand;

namespace {

constexpr int kFields = 28;
constexpr int kPendingField = 8;   // positions in a line, counted from 0
constexpr int kLastSeqField = 11;
constexpr int kEventField = 27;
constexpr long long kU32Max = 4294967295LL;
constexpr int kEvents = 9;
constexpr int kModes = 4;
constexpr int kKinds = 5;
const char* const kKindNames[kKinds] = {"tick", "command", "rejected", "force",
                                        "replaceSession"};
const char* const kModeNames[kModes] = {"ACTIVE", "HOLD_SAFE", "RELAX_SAFE", "RECOVERING"};
const char* const kEventNames[kEvents] = {
    "enteredHold", "enteredRelax", "holdTimeout", "recoveryStarted", "recoveryFailed",
    "recovered", "targetChanged", "commandRejected", "sessionReplaced"};

// Mode changes the state machine can make. A safe mode never goes straight to ACTIVE:
// with startupN and recoverN above 1, the first valid command only starts recovery.
constexpr bool kExpectedChange[kModes][kModes] = {
    /* from ACTIVE     */ {false, true, true, false},
    /* from HOLD_SAFE  */ {false, false, true, true},
    /* from RELAX_SAFE */ {false, false, false, true},
    /* from RECOVERING */ {true, true, true, false},
};

std::string show(const State& s) {
    std::ostringstream o;
    o << "mode=" << int(s.mode) << " origin=" << int(s.origin) << " tsv=" << s.ticksSinceValid
      << " streak=" << s.validStreak << " pending=" << (s.hasPending ? long(s.pendingTarget) : -1)
      << " release=" << s.releaseStreak << " hold=" << s.holdTicks
      << " lastSeq=" << (s.hasLastSeq ? long(s.lastSeq) : -1) << " target=" << s.target
      << " joints=" << s.joints.thumb << "," << s.joints.index << "," << s.joints.middle << ","
      << s.joints.ring << "," << s.joints.little << " force=" << s.lastForce
      << " startup=" << s.startup;
    return o.str();
}

std::string show(const Output& o) {
    std::ostringstream s;
    s << "joints=" << o.joints.thumb << "," << o.joints.index << "," << o.joints.middle << ","
      << o.joints.ring << "," << o.joints.little << " limit=" << o.forceLimit
      << " reply=" << int(o.reply) << " event=" << int(o.event);
    return s.str();
}

}  // namespace

int main() {
    State state = initialState();
    std::array<long, kEvents> events{};
    long changes[kModes][kModes] = {};
    long kinds[kKinds] = {};
    long kindInMode[kKinds][kModes] = {};
    long saturatedTicks = 0;
    long steps = 0, traces = 0, lineNo = 0;
    std::string line;

    while (std::getline(std::cin, line)) {
        ++lineNo;
        if (line == "R") {
            state = initialState();
            ++traces;
            continue;
        }
        std::istringstream in(line);
        long long v[kFields];
        for (int i = 0; i < kFields; ++i) {
            if (!(in >> v[i])) {
                std::fprintf(stderr, "line %ld: expected %d numbers\n", lineNo, kFields);
                return 1;
            }
        }
        long long extra;
        if (in >> extra) {
            std::fprintf(stderr, "line %ld: more than %d numbers\n", lineNo, kFields);
            return 1;
        }

        // Every number must be one a std::uint32_t field can hold. The casts below would
        // cut a larger model value down without a word. -1 means "none" and is allowed
        // only where the format has a "none": pending target, last sequence number, event.
        for (int i = 0; i < kFields; ++i) {
            const bool mayBeNone = i == kPendingField || i == kLastSeqField || i == kEventField;
            if (v[i] > kU32Max || v[i] < (mayBeNone ? -1 : 0)) {
                std::fprintf(stderr,
                             "line %ld: number %d (%lld) is out of range for a 32-bit field\n",
                             lineNo, i + 1, v[i]);
                return 1;
            }
        }
        // The one-byte fields: an input kind, mode, origin, flag, reply or event number
        // outside its list would be cut down by the casts in the same silent way.
        const struct { int field; long long max; } kSmall[] = {
            {0, 4}, {4, kModes - 1}, {5, 1}, {19, 1}, {26, 3}, {kEventField, kEvents - 1}};
        for (const auto& f : kSmall) {
            if (v[f.field] > f.max) {
                std::fprintf(stderr, "line %ld: number %d (%lld) is out of range, largest is %lld\n",
                             lineNo, f.field + 1, v[f.field], f.max);
                return 1;
            }
        }

        Input input{};
        input.kind = static_cast<InputKind>(v[0]);
        if (input.kind == InputKind::Command) {
            input.seq = static_cast<std::uint32_t>(v[1]);
            input.gesture = static_cast<std::uint32_t>(v[2]);
            input.confidence = static_cast<std::uint32_t>(v[3]);
        } else if (input.kind == InputKind::Force) {
            input.force = static_cast<std::uint32_t>(v[1]);
        }

        State want{};
        want.mode = static_cast<Mode>(v[4]);
        want.origin = static_cast<Origin>(v[5]);
        want.ticksSinceValid = static_cast<std::uint32_t>(v[6]);
        want.validStreak = static_cast<std::uint32_t>(v[7]);
        want.hasPending = v[8] >= 0;
        want.pendingTarget = want.hasPending ? static_cast<std::uint32_t>(v[8]) : 0;
        want.releaseStreak = static_cast<std::uint32_t>(v[9]);
        want.holdTicks = static_cast<std::uint32_t>(v[10]);
        want.hasLastSeq = v[11] >= 0;
        want.lastSeq = want.hasLastSeq ? static_cast<std::uint32_t>(v[11]) : 0;
        want.target = static_cast<std::uint32_t>(v[12]);
        want.joints = {static_cast<std::uint32_t>(v[13]), static_cast<std::uint32_t>(v[14]),
                       static_cast<std::uint32_t>(v[15]), static_cast<std::uint32_t>(v[16]),
                       static_cast<std::uint32_t>(v[17])};
        want.lastForce = static_cast<std::uint32_t>(v[18]);
        want.startup = v[19] != 0;

        Output wantOut{};
        wantOut.joints = {static_cast<std::uint32_t>(v[20]), static_cast<std::uint32_t>(v[21]),
                          static_cast<std::uint32_t>(v[22]), static_cast<std::uint32_t>(v[23]),
                          static_cast<std::uint32_t>(v[24])};
        wantOut.forceLimit = static_cast<std::uint32_t>(v[25]);
        wantOut.reply = static_cast<Reply>(v[26]);
        wantOut.event = static_cast<Event>(v[27]);

        const Mode before = state.mode;
        if (input.kind == InputKind::Tick && state.ticksSinceValid == params::counterMax) {
            ++saturatedTicks;
        }
        const StepResult got = step(state, input);
        if (!(got.state == want) || !(got.output == wantOut)) {
            std::fprintf(stderr,
                         "MISMATCH at line %ld (step %ld)\n  input: %s\n  before:     %s\n"
                         "  lean state: %s\n  c++ state:  %s\n  lean out:   %s\n  c++ out:    %s\n",
                         lineNo, steps + 1, line.substr(0, line.find(' ', 8)).c_str(),
                         show(state).c_str(), show(want).c_str(), show(got.state).c_str(),
                         show(wantOut).c_str(), show(got.output).c_str());
            return 1;
        }
        state = got.state;
        ++steps;
        ++kinds[static_cast<int>(input.kind)];
        ++kindInMode[static_cast<int>(input.kind)][static_cast<int>(before)];
        if (got.output.event != Event::None) ++events[static_cast<int>(got.output.event)];
        if (before != state.mode) ++changes[static_cast<int>(before)][static_cast<int>(state.mode)];
    }

    std::printf("%ld steps in %ld traces, 0 mismatches\n", steps, traces);
    bool complete = true;
    for (int e = 0; e < kEvents; ++e) {
        std::printf("  event %-16s %ld\n", kEventNames[e], events[e]);
        if (events[e] == 0) complete = false;
    }
    for (int a = 0; a < kModes; ++a) {
        for (int b = 0; b < kModes; ++b) {
            if (a == b) continue;
            if (kExpectedChange[a][b] || changes[a][b] != 0) {
                std::printf("  %-10s -> %-10s %ld%s\n", kModeNames[a], kModeNames[b], changes[a][b],
                            kExpectedChange[a][b] ? "" : "   UNEXPECTED");
            }
            if (kExpectedChange[a][b] && changes[a][b] == 0) complete = false;
            if (!kExpectedChange[a][b] && changes[a][b] != 0) complete = false;
        }
    }
    for (int k = 0; k < kKinds; ++k) {
        std::printf("  input %-14s %ld\n", kKindNames[k], kinds[k]);
        if (kinds[k] == 0) complete = false;
    }
    for (int k = 0; k < kKinds; ++k) {
        for (int m = 0; m < kModes; ++m) {
            std::printf("  input %-14s in %-10s %ld\n", kKindNames[k], kModeNames[m],
                        kindInMode[k][m]);
            if (kindInMode[k][m] == 0) complete = false;
        }
    }
    std::printf("  tick with the command age at counterMax %ld\n", saturatedTicks);
    if (saturatedTicks == 0) complete = false;
    if (steps == 0) complete = false;
    if (!complete) {
        std::fprintf(stderr, "coverage incomplete or unexpected mode change\n");
        return 1;
    }
    return 0;
}
