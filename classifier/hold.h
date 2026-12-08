// What the classifier sends for a model class. The supervisor knows the finger gestures only
// (classes below kWristClass); wrist extension is not a grip. While the model predicts wrist
// extension the classifier keeps sending the last finger gesture it predicted, so the grip
// does not change and commands stay fresh.
//
// This is demo behaviour of the untrusted classifier. No proof covers it.
//
// No QNX headers: tests/classifier_test.cpp builds this on the host.
#pragma once

#include <cstdint>

#include "../common/model.h"

namespace steadyhand::classifier {

const std::uint32_t kWristClass = model::kClasses - 1;

// The memory lasts as long as the process: a gap, a reopen, a segment start and a flat window
// do not clear it. A new process starts with none and sends rest (0) for wrist extension.
class Hold {
public:
    // The gesture to send for the class the model gave.
    //   below kWristClass: that class, and it is remembered (rest, class 0, included);
    //   kWristClass:       the remembered class, 0 before any;
    //   above kWristClass: that class unchanged and not remembered (the supervisor rejects it).
    std::uint32_t gesture(std::uint32_t modelClass) {
        if (modelClass == kWristClass) return last_;
        if (modelClass < kWristClass) last_ = modelClass;
        return modelClass;
    }

private:
    std::uint32_t last_ = 0;
};

}  // namespace steadyhand::classifier
