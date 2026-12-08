// The simulated hand: five finger joints and at most one object. Integer only and
// deterministic; the plant has no clock. One call of stepPlant() is one send period.
//
// The plant receives finger targets and a force limit from the supervisor's force reply. It
// never sees gestures and has no pose table.
//
//   * Targets and the limit are applied only from an accepted reply that says Running. Any
//     other accepted reply stops the drive: the joints keep their position and the force
//     reading keeps its last value, so a hand that grips keeps gripping while the run is
//     FAILED or waiting.
//   * While driven, each joint moves toward its target by at most kPlantJointRate per step.
//   * Penetration is the mean joint angle minus the object's contact angle, 0 if negative.
//     The contact force is penetration * kStiffnessNum / kStiffnessDen, at most forceSensorMax.
//     The reading is that force, at most the applied limit. Once the contact force has
//     reached the limit, no joint closes further; joints may still open.
//   * With no object the reading is 0 at every pose.
//   * Only reset() puts the joints at the rest pose and the reading at 0.
//
// These are simulator constants, not supervisor parameters. No QNX headers here: the file is
// also built for the host tests (tests/plant_test.cpp).
#pragma once

#include <cstdint>

#include "../common/messages.h"
#include "../common/params.h"

namespace steadyhand::sim {

inline constexpr std::uint32_t kPlantJointRate = 60;  // above maxJointRate: the plant follows the commanded ramp
inline constexpr std::uint32_t kStiffnessNum = 2;
inline constexpr std::uint32_t kStiffnessDen = 1;
inline constexpr std::uint32_t kDefaultContact = 500;  // joint units, the supervisor's 0..900

struct Plant {
    std::uint32_t joints[5]{};   // thumb, index, middle, ring, little
    std::uint32_t targets[5]{};  // from the last Running reply
    std::uint32_t limit = 0;     // applied force limit; 0 while not driven
    bool driven = false;         // the last accepted reply said Running
    bool hasObject = true;
    std::uint32_t contact = kDefaultContact;
    std::uint32_t force = 0;     // the last reading
};

// Rest pose, reading 0, not driven. The object stays as configured.
void reset(Plant& p);

// Take the actuator snapshot of an accepted reply (see acceptReply).
void apply(Plant& p, const msg::ForceReply& r);

// One send period. Returns the force reading, never above forceSensorMax.
std::uint32_t stepPlant(Plant& p);

// Whether a reply may be used: exactly sizeof(msg::ForceReply) bytes, run value in range,
// forceLimit 0 unless Running, and neither the run id nor, within a run, the generation
// behind `prev` (the last accepted reply; nullptr before the first).
bool acceptReply(const msg::ForceReply* prev, const void* bytes, long len);

}  // namespace steadyhand::sim
