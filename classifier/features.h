// Features of one window of EMG counts: the same operations, in the same order, as
// window_features() in ml/features.py. tests/test_model_parity.py compares the two.
//
// Per channel, after the window mean is removed: RMS, mean absolute value, zero crossings,
// waveform length, slope sign changes. The last three are divided by the window length, so
// windows of 409 and 410 samples compare. Zero crossings and slope sign changes ignore steps
// smaller than model::kDeadband counts.
//
// Arithmetic is double throughout. The sum of the counts is exact in a double, so the mean,
// the mean-removed samples and their differences are bit for bit those of the Python side,
// and the two counts are equal exactly. RMS, MAV and waveform length may differ in the last
// bits (order of the sums).
//
// No QNX headers.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "../common/model.h"

namespace steadyhand::classifier {

static_assert(model::kFeaturesPerChannel == 5, "rms, mav, zc, wl, ssc");

// `interleaved`: n frames of `channels` int16 counts, frame after frame, as in a hop of
// /dev/emg. Uses the actual n. Writes channels * 5 doubles, channel-major. n >= 1.
inline void windowFeatures(const std::int16_t* interleaved, std::size_t n, std::size_t channels, double* out) {
    const double deadband = static_cast<double>(model::kDeadband);
    const double count = static_cast<double>(n);
    for (std::size_t c = 0; c < channels; ++c) {
        const std::int16_t* col = interleaved + c;
        double sum = 0;
        for (std::size_t i = 0; i < n; ++i) sum += static_cast<double>(col[i * channels]);
        const double mean = sum / count;

        double squares = 0, absolute = 0, length = 0;
        std::size_t crossings = 0, slopeChanges = 0;
        double prev = 0;      // x[i-1]
        double prevStep = 0;  // x[i-1] - x[i-2]
        for (std::size_t i = 0; i < n; ++i) {
            const double x = static_cast<double>(col[i * channels]) - mean;
            squares += x * x;
            absolute += std::fabs(x);
            if (i >= 1) {
                const double step = x - prev;
                length += std::fabs(step);
                if (prev * x < 0 && std::fabs(step) >= deadband) ++crossings;
                if (i >= 2 && prevStep * step < 0 && (std::fabs(prevStep) >= deadband || std::fabs(step) >= deadband))
                    ++slopeChanges;
                prevStep = step;
            }
            prev = x;
        }
        double* f = out + c * model::kFeaturesPerChannel;
        f[0] = std::sqrt(squares / count);
        f[1] = absolute / count;
        f[2] = static_cast<double>(crossings) / count;
        f[3] = length / count;
        f[4] = static_cast<double>(slopeChanges) / count;
    }
}

}  // namespace steadyhand::classifier
