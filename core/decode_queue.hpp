#pragma once

#include "video_transport.hpp"

#include <chrono>
#include <cstddef>
#include <deque>
#include <utility>

namespace novadesk {

// Ordered encoded frames, protected by the caller's decode mutex. Unlike
// display-ready images, compressed pictures cannot be dropped independently.
// Allow a full burst of repaired frames plus two frames of scheduling jitter.
class DecodeQueue {
public:
    static constexpr std::size_t kCapacity = VideoReassembler::kMaxSlots + 2;
    using Clock = std::chrono::steady_clock;

    bool push(ReassembledFrame&& frame) {
        if (frame.video_flags & kVideoFlagKeyframe) {
            frames_.clear();  // An independent frame supersedes the pending chain.
            waiting_for_keyframe_ = false;
        } else if (waiting_for_keyframe_) {
            return false;
        } else if (frames_.size() >= kCapacity) {
            // Bound latency under sustained overload. Hold the last good image
            // and request a fresh reference instead of showing corrupt deltas.
            frames_.clear();
            waiting_for_keyframe_ = true;
            return false;
        }
        frames_.push_back(std::move(frame));
        return true;
    }

    bool empty() const { return frames_.empty(); }

    ReassembledFrame pop() {
        auto frame = std::move(frames_.front());
        frames_.pop_front();
        return frame;
    }

    // For a hard decode failure only. "Need more input" is normal buffering.
    void on_decode_error() {
        // A newer keyframe may have arrived while the decoder was working.
        if (!frames_.empty() && (frames_.front().video_flags & kVideoFlagKeyframe)) return;
        frames_.clear();
        waiting_for_keyframe_ = true;
    }

    bool poll_pli(Clock::time_point now) {
        if (!waiting_for_keyframe_ || now < next_pli_) return false;
        next_pli_ = now + std::chrono::milliseconds(250);
        return true;
    }

private:
    std::deque<ReassembledFrame> frames_;
    bool waiting_for_keyframe_ = false;
    Clock::time_point next_pli_ = Clock::time_point::min();
};

} // namespace novadesk
