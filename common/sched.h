// The scheduling table: priority and CPU of every process and thread of the real pipeline.
// All SCHED_FIFO. Reasons, the order they follow and how the values were read back from the
// kernel are in docs/scheduling.md. These are settings for the QEMU guest (2 virtual CPUs),
// not a design for hardware.
//
// The launcher sets its own priority and, at posix_spawn, policy, priority and run mask of
// each child. The supervisor sets its priority again itself, hand-sim gives its telemetry
// thread its own. Nothing else in the repository holds one of these numbers.
#pragma once

namespace steadyhand::sched {

constexpr int kNotPinned = -1;

struct Entry {
    int priority;
    int cpu;   // kNotPinned: every CPU
};

constexpr Entry kSupervisor{40, 0};
constexpr Entry kEmgResmgr{30, 1};          // every thread
constexpr Entry kHandSim{20, 0};            // physics and force exchange
constexpr Entry kLoad{15, 1};               // the starvation load (load/main.cpp), started by the launcher
constexpr Entry kClassifier{10, 1};
constexpr Entry kLauncher{8, kNotPinned};   // both threads
constexpr Entry kTelemetry{5, 0};           // hand-sim's telemetry thread
constexpr Entry kFaultctl{5, kNotPinned};   // reserved: faultctl sets nothing itself yet

}  // namespace steadyhand::sched
