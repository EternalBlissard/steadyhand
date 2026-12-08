// The classifier's window: the last four contiguous hops of /dev/emg, and the two small
// decisions made on it (exactly flat, and the Q15 confidence). classifier/main.cpp adds the
// device, the model and the messages; tests/classifier_test.cpp runs this part on the host.
//
// One window per hop once four contiguous hops are held (stride one hop, as window_bounds()
// in ml/features.py). A window never holds hops from two sides of a gap or of a segment start.
//
// No QNX headers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../common/emg_stream.h"

namespace steadyhand::classifier {

enum class Push {
    None,     // hop kept; fewer than four contiguous hops held
    Window,   // hop kept; samples() is the window of the last four hops
    Gap,      // hop number not previous + 1, or `overruns` rose: everything dropped, this hop
              // too. The caller reopens the device and starts again at the live head.
    Segment,  // a kSegmentStart hop while hops were held: they were dropped, this hop is the
              // first of the next window
};

struct Assembler {
    // `maxHopSamples`: the longest hop the stream can deliver (emg::maxHopSamples(rate)).
    // A hop with more samples than that must not be pushed.
    Assembler(std::uint32_t channels, std::uint32_t maxHopSamples);

    // `samples`: h.nSamples frames of `channels` counts, interleaved, as read from the device.
    Push push(const emg::HopHeader& h, const std::int16_t* samples);

    // Forget every hop and the overrun count: the state after a new open.
    void reset();

    // The hops held, oldest first; a complete window when hops() == emg::kHopsPerWindow.
    std::size_t hops() const { return held_; }
    const emg::HopHeader& first() const { return headers_[0]; }
    const emg::HopHeader& last() const { return headers_[held_ - 1]; }
    const std::int16_t* samples() const { return data_.data(); }
    std::size_t nSamples() const { return frames_; }  // frames, all hops held together

  private:
    std::uint32_t channels_;
    std::vector<std::int16_t> data_;
    emg::HopHeader headers_[emg::kHopsPerWindow];
    std::size_t held_ = 0;
    std::size_t frames_ = 0;
    bool any_ = false;  // a hop was pushed since the last reset
    std::uint64_t lastHop_ = 0;
    std::uint32_t lastOverruns_ = 0;
};

// True when every channel is constant over the n frames (the constants may differ between
// channels). This is an exactly flat window and nothing more: not absence of movement, not a
// valid rest, not one dead channel, not noise. n == 0: false.
bool isFlat(const std::int16_t* interleaved, std::size_t n, std::size_t channels);

// A softmax score as Command.confidence: score * 32767, truncated. Below 0 or not a number
// gives 0; above 1 gives 32767.
std::uint32_t toQ15(float score);

}  // namespace steadyhand::classifier
