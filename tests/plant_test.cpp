// Host tests for the simulated hand (hand-sim/plant.cpp): joint motion, the contact force,
// what is applied in which run status, the reset, and which replies are refused.
//
//   plant_test
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cstdio>
#include <cstring>
#include <string>

#include "../common/messages.h"
#include "../common/params.h"
#include "../hand-sim/plant.h"

using namespace steadyhand;
namespace p = steadyhand::params;
using sim::Plant;

namespace {

int checks = 0;
int failures = 0;

void expect(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAIL %s\n", what.c_str());
    }
}

msg::ForceReply reply(msg::Run run, std::uint32_t target, std::uint32_t limit, std::uint32_t runId = 1,
                      std::uint32_t generation = 1) {
    msg::ForceReply r{};
    r.runId = runId;
    r.generation = generation;
    r.run = run;
    for (std::uint32_t& t : r.targets) t = target;
    r.forceLimit = limit;
    return r;
}

bool allAt(const Plant& pl, std::uint32_t angle) {
    for (std::uint32_t j : pl.joints)
        if (j != angle) return false;
    return true;
}

bool same(const Plant& a, const Plant& b) {
    return std::memcmp(a.joints, b.joints, sizeof a.joints) == 0 &&
           std::memcmp(a.targets, b.targets, sizeof a.targets) == 0 && a.limit == b.limit &&
           a.driven == b.driven && a.hasObject == b.hasObject && a.contact == b.contact && a.force == b.force;
}

// Drive toward `target` under `limit` for `steps` periods. Returns the largest reading.
std::uint32_t drive(Plant& pl, std::uint32_t target, std::uint32_t limit, int steps) {
    sim::apply(pl, reply(msg::Run::Running, target, limit));
    std::uint32_t largest = 0;
    for (int i = 0; i < steps; ++i) {
        const std::uint32_t f = sim::stepPlant(pl);
        if (f > largest) largest = f;
    }
    return largest;
}

void motion() {
    {   // joints follow the targets at the plant rate, and stop on them
        Plant pl;
        pl.hasObject = false;
        sim::apply(pl, reply(msg::Run::Running, 100, p::forceCap));
        sim::stepPlant(pl);
        expect(allAt(pl, sim::kPlantJointRate), "motion: one step moves each joint by the rate");
        sim::stepPlant(pl);
        expect(allAt(pl, 100), "motion: the last step stops on the target");
        sim::stepPlant(pl);
        expect(allAt(pl, 100), "motion: no movement at the target");
        sim::apply(pl, reply(msg::Run::Running, 0, p::forceCap));
        sim::stepPlant(pl);
        expect(allAt(pl, 40), "motion: opening uses the same rate");
        sim::stepPlant(pl);
        expect(allAt(pl, 0), "motion: opening stops at 0 without wrapping");
    }
    {   // each joint has its own target
        Plant pl;
        pl.hasObject = false;
        msg::ForceReply r = reply(msg::Run::Running, 0, p::forceCap);
        const std::uint32_t pose[5] = {800, 100, 900, 900, 900};
        for (int i = 0; i < 5; ++i) r.targets[i] = pose[i];
        sim::apply(pl, r);
        for (int i = 0; i < 20; ++i) sim::stepPlant(pl);
        expect(std::memcmp(pl.joints, pose, sizeof pose) == 0, "motion: five joints reach five different targets");
    }
    {   // the plant keeps up with the supervisor's ramp
        expect(sim::kPlantJointRate > p::maxJointRate, "motion: plant rate is above maxJointRate");
        Plant pl;
        pl.hasObject = false;
        bool followed = true;
        for (std::uint32_t t = p::maxJointRate; t <= 900; t += p::maxJointRate) {
            sim::apply(pl, reply(msg::Run::Running, t, p::forceCap));
            sim::stepPlant(pl);
            if (!allAt(pl, t)) followed = false;
        }
        expect(followed, "motion: a target ramp at maxJointRate is followed step for step");
    }
}

void applying() {
    const msg::Run notRunning[] = {msg::Run::WaitingForForce, msg::Run::Failed};
    for (msg::Run run : notRunning) {
        const std::string tag = run == msg::Run::Failed ? "failed" : "waiting";
        {   // from rest: targets in such a reply move nothing
            Plant pl;
            sim::apply(pl, reply(run, 900, 0));
            for (int i = 0; i < 10; ++i) sim::stepPlant(pl);
            expect(allAt(pl, 0) && pl.force == 0 && pl.limit == 0 && !pl.driven,
                   "apply: nothing applied from a " + tag + " reply");
        }
        {   // while gripping: joints frozen, the hand keeps gripping
            Plant pl;
            drive(pl, 900, p::forceCap, 30);
            const Plant gripping = pl;
            sim::apply(pl, reply(run, 0, 0));
            bool frozen = true;
            for (int i = 0; i < 50; ++i)
                if (sim::stepPlant(pl) != gripping.force) frozen = false;
            expect(frozen && gripping.force > p::holdThreshold, "apply: " + tag + " while gripping keeps the force");
            expect(std::memcmp(pl.joints, gripping.joints, sizeof pl.joints) == 0 && pl.limit == 0,
                   "apply: " + tag + " while gripping freezes the joints, limit 0");
        }
    }
    {   // a Running reply after a frozen spell drives again
        Plant pl;
        drive(pl, 900, p::forceCap, 30);
        sim::apply(pl, reply(msg::Run::Failed, 0, 0));
        sim::stepPlant(pl);
        drive(pl, 0, p::forceCap, 30);
        expect(allAt(pl, 0) && pl.force == 0, "apply: Running after a frozen spell opens the hand");
    }
}

void forces() {
    {   // no object: 0 at every pose, also with joints at different angles
        Plant pl;
        pl.hasObject = false;
        bool zero = true;
        for (std::uint32_t t = 0; t <= 900; t += 20) {
            sim::apply(pl, reply(msg::Run::Running, t, p::forceCap));
            for (int i = 0; i < 3; ++i)
                if (sim::stepPlant(pl) != 0) zero = false;
        }
        expect(zero && allAt(pl, 900), "force: empty hand reads 0 at every pose up to fully closed");
    }
    {   // default object, grip pose (gesture 2: all joints 900), every limit the supervisor may grant
        bool bounded = true, holds = true, stops = true;
        for (std::uint32_t limit = 0; limit <= p::forceCap; limit += 25) {
            Plant pl;
            const std::uint32_t largest = drive(pl, 900, limit, 40);
            if (largest > limit || largest > p::forceSensorMax) bounded = false;
            if (limit > p::holdThreshold && pl.force <= p::holdThreshold) holds = false;
            const Plant settled = pl;
            sim::stepPlant(pl);
            if (!same(pl, settled)) stops = false;
        }
        expect(bounded, "force: the reading never exceeds the limit or forceSensorMax");
        expect(holds, "force: the grip pose rises past holdThreshold whenever the limit allows");
        expect(stops, "force: the grip settles");
    }
    {   // the reading with the default object and the largest limit
        Plant pl;
        drive(pl, 900, p::forceCap, 40);
        expect(pl.force > p::holdThreshold && pl.force <= p::forceCap, "force: grip at forceCap holds");
        expect(p::holdThreshold == 100 && p::forceSensorMax == 1023, "force: thresholds as the tests assume");
    }
    {   // joints stop closing once the force has reached the limit, and may still open
        Plant pl;
        drive(pl, 900, 200, 40);
        expect(pl.force == 200 && !allAt(pl, 900), "force: closing stops at the limit, short of the target");
        const Plant held = pl;
        sim::stepPlant(pl);
        expect(same(pl, held), "force: no further closing at the limit");
        drive(pl, 100, 200, 40);
        expect(allAt(pl, 100) && pl.force == 0, "force: opening from the limit is not blocked; force back to 0");
    }
    {   // a very stiff limit cannot push the reading past the sensor range
        Plant pl;
        pl.contact = 0;
        const std::uint32_t largest = drive(pl, 900, 5000, 40);
        expect(largest == p::forceSensorMax, "force: reading saturates at forceSensorMax");
    }
    {   // open pose (gesture 1: all joints 100) with the default object: no contact
        Plant pl;
        expect(drive(pl, 100, p::forceCap, 40) == 0, "force: the open pose does not touch the default object");
    }
    {   // the same inputs give the same readings
        Plant a, b;
        bool equal = true;
        for (int i = 0; i < 60; ++i) {
            const msg::ForceReply r = reply(msg::Run::Running, i < 30 ? 900 : 300, 600);
            sim::apply(a, r);
            sim::apply(b, r);
            if (sim::stepPlant(a) != sim::stepPlant(b)) equal = false;
        }
        expect(equal && same(a, b), "force: deterministic");
    }
}

void resetting() {
    Plant pl;
    pl.contact = 450;
    drive(pl, 900, p::forceCap, 40);
    expect(pl.force > 0, "reset: gripping before the reset");
    sim::reset(pl);
    expect(allAt(pl, 0) && pl.force == 0 && pl.limit == 0 && !pl.driven, "reset: rest pose, force 0, not driven");
    expect(sim::stepPlant(pl) == 0 && allAt(pl, 0), "reset: old targets do not move the hand afterwards");
    expect(pl.hasObject && pl.contact == 450, "reset: the object stays as configured");
    Plant empty;
    empty.hasObject = false;
    sim::reset(empty);
    expect(!empty.hasObject, "reset: an empty hand stays empty");
}

void replies() {
    const msg::ForceReply prev = reply(msg::Run::Running, 900, 600, 3, 10);
    struct Case {
        const char* what;
        msg::ForceReply r;
        long len;
        bool withPrev;
        bool accepted;
    };
    msg::ForceReply badRun = reply(msg::Run::Running, 0, 0, 3, 11);
    badRun.run = static_cast<msg::Run>(3);
    const long size = static_cast<long>(sizeof(msg::ForceReply));
    const Case cases[] = {
        {"first reply, waiting", reply(msg::Run::WaitingForForce, 0, 0, 0, 0), size, false, true},
        {"first reply, running", reply(msg::Run::Running, 900, 600, 1, 1), size, false, true},
        {"same run, same generation", reply(msg::Run::Running, 900, 600, 3, 10), size, true, true},
        {"same run, later generation", reply(msg::Run::Running, 100, 600, 3, 11), size, true, true},
        {"later run, generation starts again", reply(msg::Run::Running, 100, 600, 4, 1), size, true, true},
        {"failed, limit 0", reply(msg::Run::Failed, 900, 0, 3, 10), size, true, true},
        {"one byte short", reply(msg::Run::Running, 100, 600, 3, 11), size - 1, true, false},
        {"empty", reply(msg::Run::Running, 100, 600, 3, 11), 0, true, false},
        {"one byte long", reply(msg::Run::Running, 100, 600, 3, 11), size + 1, true, false},
        {"negative length", reply(msg::Run::Running, 100, 600, 3, 11), -1, true, false},
        {"run id goes back", reply(msg::Run::Running, 100, 600, 2, 50), size, true, false},
        {"generation goes back", reply(msg::Run::Running, 100, 600, 3, 9), size, true, false},
        {"limit while failed", reply(msg::Run::Failed, 900, 600, 3, 11), size, true, false},
        {"limit while waiting", reply(msg::Run::WaitingForForce, 0, 1, 3, 11), size, true, false},
        {"run value out of range", badRun, size, true, false},
    };
    for (const Case& c : cases) {
        unsigned char bytes[sizeof(msg::ForceReply) + 8] = {};
        std::memcpy(bytes, &c.r, sizeof c.r);
        const bool got = sim::acceptReply(c.withPrev ? &prev : nullptr, bytes, c.len);
        expect(got == c.accepted, std::string("reply: ") + c.what + (c.accepted ? " accepted" : " refused"));
    }
    {   // a refused reply is not applied: the caller's plant is as before (the rule main.cpp follows)
        Plant pl;
        drive(pl, 900, 600, 40);
        const Plant before = pl;
        const msg::ForceReply bad = reply(msg::Run::Failed, 0, 600, 3, 11);
        if (sim::acceptReply(&prev, &bad, size)) sim::apply(pl, bad);
        expect(same(pl, before), "reply: a refused reply leaves the plant unchanged");
    }
}

}  // namespace

int main() {
    motion();
    applying();
    forces();
    resetting();
    replies();
    if (failures != 0) {
        printf("plant_test: %d of %d expectation(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("plant_test: %d expectation(s) hold\n", checks);
    return 0;
}
