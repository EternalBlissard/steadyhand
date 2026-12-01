// The exported model (common/model.h) applied to one feature vector, as predict() in
// ml/train.py does it: preprocessing in double, the model and the softmax in float.
// tests/test_model_parity.py compares the scores with a Python reference.
//
// No QNX headers.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "../common/model.h"

namespace steadyhand::classifier {

static_assert(model::kFeatures == model::kChannels * model::kFeaturesPerChannel, "feature count");
static_assert(model::kW1.size() == model::kHidden1 * model::kFeatures && model::kB1.size() == model::kHidden1, "layer 1");
static_assert(model::kW2.size() == model::kHidden2 * model::kHidden1 && model::kB2.size() == model::kHidden2, "layer 2");
static_assert(model::kW3.size() == model::kClasses * model::kHidden2 && model::kB3.size() == model::kClasses, "layer 3");

// log1p on the features marked in kLogFeature, minus the training mean, over the training
// standard deviation, in double; then cast to float. `features`: kFeatures values,
// channel-major (windowFeatures()). `out`: kFeatures values.
inline void preprocess(const double* features, float* out) {
    for (std::size_t i = 0; i < model::kFeatures; ++i) {
        double v = features[i];
        if (model::kLogFeature[i % model::kFeaturesPerChannel]) v = std::log1p(v);
        out[i] = static_cast<float>((v - model::kMean[i]) / model::kStd[i]);
    }
}

namespace detail {

// out[o] = bias[o] + sum over i of weights[o * nIn + i] * in[i], summed in index order.
inline void linear(const float* weights, const float* bias, const float* in, std::size_t nIn, std::size_t nOut,
                   float* out, bool relu) {
    for (std::size_t o = 0; o < nOut; ++o) {
        const float* row = weights + o * nIn;
        float acc = bias[o];
        for (std::size_t i = 0; i < nIn; ++i) acc += row[i] * in[i];
        out[o] = relu && acc < 0.0f ? 0.0f : acc;
    }
}

}  // namespace detail

// Softmax scores of the kClasses classes, in class order (model::kClassNames).
inline void scores(const double* features, float* out) {
    float x[model::kFeatures];
    float h1[model::kHidden1];
    float h2[model::kHidden2];
    float z[model::kClasses];
    preprocess(features, x);
    detail::linear(model::kW1.data(), model::kB1.data(), x, model::kFeatures, model::kHidden1, h1, true);
    detail::linear(model::kW2.data(), model::kB2.data(), h1, model::kHidden1, model::kHidden2, h2, true);
    detail::linear(model::kW3.data(), model::kB3.data(), h2, model::kHidden2, model::kClasses, z, false);
    float top = z[0];
    for (std::size_t i = 1; i < model::kClasses; ++i)
        if (z[i] > top) top = z[i];
    float sum = 0.0f;
    for (std::size_t i = 0; i < model::kClasses; ++i) {
        out[i] = std::exp(z[i] - top);
        sum += out[i];
    }
    for (std::size_t i = 0; i < model::kClasses; ++i) out[i] /= sum;
}

// The class with the largest score; the first one on a tie, as argmax.
inline std::uint32_t bestClass(const float* classScores) {
    std::uint32_t best = 0;
    for (std::uint32_t i = 1; i < model::kClasses; ++i)
        if (classScores[i] > classScores[best]) best = i;
    return best;
}

}  // namespace steadyhand::classifier
