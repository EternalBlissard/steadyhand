#include "plant.h"

#include <algorithm>
#include <cstring>

namespace steadyhand::sim {

namespace {

// Contact force at the current pose, before the limit.
std::uint32_t contactForce(const Plant& p) {
    if (!p.hasObject) return 0;
    std::uint32_t sum = 0;
    for (std::uint32_t j : p.joints) sum += j;
    const std::uint32_t mean = sum / 5;
    if (mean <= p.contact) return 0;
    const std::uint64_t f = static_cast<std::uint64_t>(mean - p.contact) * kStiffnessNum / kStiffnessDen;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(f, params::forceSensorMax));
}

}  // namespace

void reset(Plant& p) {
    for (std::uint32_t& j : p.joints) j = 0;
    for (std::uint32_t& t : p.targets) t = 0;
    p.limit = 0;
    p.driven = false;
    p.force = 0;
}

void apply(Plant& p, const msg::ForceReply& r) {
    if (r.run != msg::Run::Running) {
        p.driven = false;
        p.limit = 0;
        return;
    }
    for (int i = 0; i < 5; ++i) p.targets[i] = r.targets[i];
    p.limit = r.forceLimit;
    p.driven = true;
}

std::uint32_t stepPlant(Plant& p) {
    if (!p.driven) return p.force;
    const std::uint32_t before = contactForce(p);
    const bool atLimit = before > 0 && before >= p.limit;
    for (int i = 0; i < 5; ++i) {
        std::uint32_t& j = p.joints[i];
        const std::uint32_t t = p.targets[i];
        if (t > j) {
            if (!atLimit) j = std::min(t, j + kPlantJointRate);
        } else if (t < j) {
            j = std::max(t, j > kPlantJointRate ? j - kPlantJointRate : 0u);
        }
    }
    p.force = std::min(contactForce(p), p.limit);
    return p.force;
}

bool acceptReply(const msg::ForceReply* prev, const void* bytes, long len) {
    if (len != static_cast<long>(sizeof(msg::ForceReply))) return false;
    msg::ForceReply r;
    std::memcpy(&r, bytes, sizeof r);
    if (static_cast<unsigned>(r.run) > static_cast<unsigned>(msg::Run::Failed)) return false;
    if (r.run != msg::Run::Running && r.forceLimit != 0) return false;
    if (prev != nullptr) {
        if (r.runId < prev->runId) return false;
        if (r.runId == prev->runId && r.generation < prev->generation) return false;
    }
    return true;
}

}  // namespace steadyhand::sim
