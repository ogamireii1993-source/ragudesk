#include "video_transport.hpp"

#include <algorithm>

namespace novadesk {

std::vector<std::vector<uint8_t>> VideoFragmenter::fragment_frame(uint32_t frame_id,
                                                                  uint8_t video_flags,
                                                                  uint64_t capture_ts_us,
                                                                  const uint8_t* data,
                                                                  size_t len) {
    size_t frag_count = std::max<size_t>(1, (len + kUdpFragPayload - 1) / kUdpFragPayload);
    std::vector<std::vector<uint8_t>> out;
    out.reserve(frag_count);

    for (size_t i = 0; i < frag_count; ++i) {
        size_t off = i * kUdpFragPayload;
        size_t chunk = std::min(kUdpFragPayload, len - off);

        ByteWriter w(18 + chunk);
        w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FRAG));
        w.write_u32(frame_id);
        w.write_u16(static_cast<uint16_t>(i));
        w.write_u16(static_cast<uint16_t>(frag_count));
        w.write_u8(video_flags);
        w.write_u64(capture_ts_us);
        w.write_bytes(data + off, chunk);
        out.push_back(std::move(w.data()));
    }

    std::lock_guard<std::mutex> lk(mu_);
    ring_[cursor_].frame_id = frame_id;
    ring_[cursor_].frags = out;
    cursor_ = (cursor_ + 1) % kRingSize;

    return out;
}

std::vector<std::vector<uint8_t>> VideoFragmenter::get_nack_retransmits(uint32_t frame_id,
                                                                        uint16_t base_idx,
                                                                        uint64_t missing_mask) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::vector<uint8_t>> out;
    for (const auto& entry : ring_) {
        if (entry.frame_id == frame_id && !entry.frags.empty()) {
            for (uint16_t bit = 0; bit < 64; ++bit) {
                if (missing_mask & (1ULL << bit)) {
                    size_t idx = static_cast<size_t>(base_idx) + bit;
                    if (idx < entry.frags.size()) {
                        out.push_back(entry.frags[idx]);
                    }
                }
            }
            break;
        }
    }
    return out;
}

// ============================================================================
// VideoReassembler
// ============================================================================
void VideoReassembler::reset() {
    for (auto& s : slots_) s = Slot{};
    last_delivered_frame_ = 0;
    has_delivered_ = false;
    waiting_for_idr_ = false;
}

void VideoReassembler::push_fragment(const uint8_t* payload, size_t len,
                                     std::vector<ReassembledFrame>& out_frames) {
    // 1 (type) + 4 (frame_id) + 2 (idx) + 2 (count) + 1 (flags) + 8 (ts) = 18 bytes header
    if (len < 18) return;
    ByteReader r(payload, len);
    uint8_t msg_type = r.read_u8();
    if (msg_type != static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FRAG)) return;

    uint32_t frame_id = r.read_u32();
    uint16_t frag_idx = r.read_u16();
    uint16_t frag_count = r.read_u16();
    uint8_t video_flags = r.read_u8();
    uint64_t capture_ts_us = r.read_u64();
    if (!r.ok() || frag_count == 0 || frag_count > 4096 || frag_idx >= frag_count) return;

    if (has_delivered_ && static_cast<int32_t>(frame_id - last_delivered_frame_) <= 0) {
        return; // Late fragment for an already delivered/superseded frame
    }

    auto now = std::chrono::steady_clock::now();

    Slot* target = nullptr;
    Slot* oldest = nullptr;
    for (auto& s : slots_) {
        if (s.active && s.frame_id == frame_id) {
            target = &s;
            break;
        }
        if (!s.active && !oldest) oldest = &s;
    }

    if (!target) {
        if (!oldest) {
            // Evict the oldest slot (lowest frame_id)
            oldest = &slots_[0];
            for (size_t i = 1; i < kMaxSlots; ++i) {
                if (static_cast<int32_t>(slots_[i].frame_id - oldest->frame_id) < 0) {
                    oldest = &slots_[i];
                }
            }
            ++frames_dropped_;
        }
        target = oldest;
        target->active = true;
        target->frame_id = frame_id;
        target->video_flags = video_flags;
        target->capture_ts_us = capture_ts_us;
        target->frag_count = frag_count;
        target->received_count = 0;
        target->frags.assign(frag_count, {});
        target->present.assign(frag_count, 0);
        target->first_rx = now;
        target->last_nack = now;
        target->nack_rounds = 0;
    }

    if (frag_count != target->frag_count) return;

    if (!target->present[frag_idx]) {
        target->present[frag_idx] = 1;
        target->frags[frag_idx].assign(r.ptr(), r.ptr() + r.remaining());
        ++target->received_count;
    }

    if (target->received_count == target->frag_count) {
        size_t total_bytes = 0;
        for (const auto& f : target->frags) total_bytes += f.size();

        ReassembledFrame rf;
        rf.frame_id = target->frame_id;
        rf.video_flags = target->video_flags;
        rf.capture_ts_us = target->capture_ts_us;
        rf.data.reserve(total_bytes);
        for (const auto& f : target->frags) {
            rf.data.insert(rf.data.end(), f.begin(), f.end());
        }

        // Low-latency rule: never hold newer completed frames behind an older incomplete frame,
        // so drop any older active slots when we deliver this frame!
        for (auto& s : slots_) {
            if (s.active && static_cast<int32_t>(s.frame_id - rf.frame_id) <= 0) {
                if (s.frame_id != rf.frame_id) ++frames_dropped_;
                s.active = false;
            }
        }

        last_delivered_frame_ = rf.frame_id;
        has_delivered_ = true;
        if (rf.video_flags & kVideoFlagKeyframe) {
            waiting_for_idr_ = false;
        }
        ++frames_completed_;
        out_frames.push_back(std::move(rf));
    }
}

void VideoReassembler::poll_maintenance(std::vector<NackRequest>& out_nacks, bool& request_pli) {
    out_nacks.clear();
    request_pli = false;
    auto now = std::chrono::steady_clock::now();

    for (auto& s : slots_) {
        if (!s.active) continue;
        auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - s.first_rx).count();
        int64_t max_age_ms = (s.video_flags & kVideoFlagKeyframe) ? 65 : 45;
        if (age_ms > max_age_ms) {
            s.active = false;
            ++frames_dropped_;
            waiting_for_idr_ = true;
            if (now - last_pli_sent_ >= std::chrono::milliseconds(300)) {
                last_pli_sent_ = now;
                request_pli = true;
            }
            continue;
        }

        auto since_nack_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - s.last_nack).count();
        bool should_nack = (s.nack_rounds == 0 && age_ms >= 4) ||
                           (s.nack_rounds == 1 && since_nack_ms >= 8) ||
                           (s.nack_rounds == 2 && since_nack_ms >= 12);
        if (should_nack && s.nack_rounds < 3) {
            s.last_nack = now;
            ++s.nack_rounds;

            for (uint16_t base = 0; base < s.frag_count; base += 64) {
                uint64_t mask = 0;
                uint16_t end = std::min<uint16_t>(s.frag_count, base + 64);
                for (uint16_t idx = base; idx < end; ++idx) {
                    if (!s.present[idx]) {
                        mask |= (1ULL << (idx - base));
                    }
                }
                if (mask != 0) {
                    out_nacks.push_back(NackRequest{s.frame_id, base, mask});
                    ++nacks_sent_;
                }
            }
        }
    }
}

} // namespace novadesk
