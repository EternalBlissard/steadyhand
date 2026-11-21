// Differential test: replay traces produced by the Lean model (`lake exe tracegen`)
// through the C++ twin and compare the full state and output after every step.
//
//   trace_replay < trace.txt
//
// Exits 1 at the first mismatch, printing the line number and both values. On success
// prints the number of steps and which events and mode changes the traces exercised.
// A missing event or mode change is reported and also fails the run, so a trace file
// that stops covering a transition cannot pass silently.
#include <array>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>

#include "../supervisor/step.h"

using namespace steadyhand;

namespace {

constexpr int kFields = 28;
constexpr int kEvents = 9;
constexpr int kModes = 4;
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
        long v[kFields];
        for (int i = 0; i < kFields; ++i) {
            if (!(in >> v[i])) {
                std::fprintf(stderr, "line %ld: expected %d numbers\n", lineNo, kFields);
                return 1;
            }
        }
        long extra;
        if (in >> extra) {
            std::fprintf(stderr, "line %ld: more than %d numbers\n", lineNo, kFields);
            return 1;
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
    if (steps == 0) complete = false;
    if (!complete) {
        std::fprintf(stderr, "coverage incomplete or unexpected mode change\n");
        return 1;
    }
    return 0;
}
