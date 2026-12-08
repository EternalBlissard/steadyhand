#include "window.h"

#include <cstring>

namespace steadyhand::classifier {

Assembler::Assembler(std::uint32_t channels, std::uint32_t maxHopSamples)
    : channels_(channels), data_(static_cast<std::size_t>(emg::kHopsPerWindow) * maxHopSamples * channels) {}

void Assembler::reset() {
    held_ = 0;
    frames_ = 0;
    any_ = false;
    lastHop_ = 0;
    lastOverruns_ = 0;
}

Push Assembler::push(const emg::HopHeader& h, const std::int16_t* samples) {
    // After an open the overrun count starts at 0, so a first hop that already reports a loss
    // is a gap as well: a backlog is waiting behind it.
    const bool gap = h.overruns > lastOverruns_ || (any_ && h.hop != lastHop_ + 1);
    if (gap) {
        reset();
        return Push::Gap;
    }
    any_ = true;
    lastHop_ = h.hop;
    lastOverruns_ = h.overruns;

    Push result = Push::None;
    if ((h.flags & emg::kSegmentStart) != 0 && held_ > 0) {
        held_ = 0;
        frames_ = 0;
        result = Push::Segment;
    }
    if (held_ == emg::kHopsPerWindow) {
        const std::size_t drop = headers_[0].nSamples;
        std::memmove(data_.data(), data_.data() + drop * channels_, (frames_ - drop) * channels_ * sizeof(std::int16_t));
        for (std::size_t i = 1; i < held_; ++i) headers_[i - 1] = headers_[i];
        frames_ -= drop;
        --held_;
    }
    std::memcpy(data_.data() + frames_ * channels_, samples,
                static_cast<std::size_t>(h.nSamples) * channels_ * sizeof(std::int16_t));
    headers_[held_++] = h;
    frames_ += h.nSamples;
    if (held_ == emg::kHopsPerWindow) return Push::Window;
    return result;
}

bool isFlat(const std::int16_t* interleaved, std::size_t n, std::size_t channels) {
    if (n == 0) return false;
    for (std::size_t i = 1; i < n; ++i)
        if (std::memcmp(interleaved, interleaved + i * channels, channels * sizeof(std::int16_t)) != 0) return false;
    return true;
}

std::uint32_t toQ15(float score) {
    if (!(score > 0.0f)) return 0;
    if (score >= 1.0f) return 32767;
    return static_cast<std::uint32_t>(static_cast<double>(score) * 32767.0);
}

}  // namespace steadyhand::classifier
