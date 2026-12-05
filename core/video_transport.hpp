#pragma once

#include "protocol.hpp"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace novadesk {

// Host-side fragmenter + short ring buffer for NACK micro-retransmissions
class VideoFragmenter {
public:
    static constexpr size_t kRingSize = 16;

    // Splits an encoded frame into UDP_VIDEO_FRAG payloads (each prefixed with UdpMsgType::UDP_VIDEO_FRAG)
    std::vector<std::vector<uint8_t>> fragment_frame(uint32_t frame_id,
                                                     uint8_t video_flags,
                                                     uint64_t capture_ts_us,
                                                     const uint8_t* data,
                                                     size_t len);

    // Fetch missing fragments matching bitmask [base_idx .. base_idx+63]
    std::vector<std::vector<uint8_t>> get_nack_retransmits(uint32_t frame_id,
                                                           uint16_t base_idx,
                                                           uint64_t missing_mask);

private:
    struct CachedFrame {
        uint32_t frame_id = 0;
        std::vector<std::vector<uint8_t>> frags;
    };

    std::mutex mu_;
    CachedFrame ring_[kRingSize];
    size_t cursor_ = 0;
};

struct ReassembledFrame {
    uint32_t frame_id = 0;
    uint8_t video_flags = 0;
    uint64_t capture_ts_us = 0;
    std::vector<uint8_t> data;
};

struct NackRequest {
    uint32_t frame_id = 0;
    uint16_t base_idx = 0;
    uint64_t missing_mask = 0;
};

// Client-side ultra-low-latency frame reassembler with NACK + PLI generation
class VideoReassembler {
public:
    static constexpr size_t kMaxSlots = 6;

    // Feed a decrypted UDP_VIDEO_FRAG payload (starting at byte 0 = UdpMsgType).
    // If one or more frames complete in order, appends them to out_frames.
    void push_fragment(const uint8_t* payload, size_t len, std::vector<ReassembledFrame>& out_frames);

    // Periodic maintenance (every ~3ms): generates NACKs for missing fragments (>=4ms old)
    // and sets request_pli=true (debounced >=300ms) if an incomplete frame stalls.
    void poll_maintenance(std::vector<NackRequest>& out_nacks, bool& request_pli);

    void reset();

    uint64_t frames_completed() const { return frames_completed_; }
    uint64_t frames_dropped() const { return frames_dropped_; }
    uint64_t nacks_sent() const { return nacks_sent_; }
    bool waiting_for_idr() const { return waiting_for_idr_; }

private:
    struct Slot {
        bool active = false;
        uint32_t frame_id = 0;
        uint8_t video_flags = 0;
        uint64_t capture_ts_us = 0;
        uint16_t frag_count = 0;
        uint16_t received_count = 0;
        std::vector<std::vector<uint8_t>> frags;
        std::vector<uint8_t> present;
        std::chrono::steady_clock::time_point first_rx;
        std::chrono::steady_clock::time_point last_nack;
        int nack_rounds = 0;
    };

    Slot slots_[kMaxSlots];
    uint32_t last_delivered_frame_ = 0;
    bool has_delivered_ = false;
    bool waiting_for_idr_ = false;
    std::chrono::steady_clock::time_point last_pli_sent_{};
    uint64_t frames_completed_ = 0;
    uint64_t frames_dropped_ = 0;
    uint64_t nacks_sent_ = 0;
};

} // namespace novadesk
