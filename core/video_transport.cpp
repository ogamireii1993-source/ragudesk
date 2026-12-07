#include "video_transport.hpp"
#include "fec.hpp"

#include <algorithm>
#include <cstring>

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

std::vector<std::vector<uint8_t>> VideoFragmenter::generate_fec_packets(
    uint32_t frame_id,
    uint8_t video_flags,
    uint64_t capture_ts_us,
    const std::vector<std::vector<uint8_t>>& frags,
    uint8_t parity_per_block) {
    std::vector<std::vector<uint8_t>> out;
    if (frags.empty() || parity_per_block == 0 || frags.size() > 4096) return out;

    const uint8_t m = static_cast<uint8_t>(std::min<size_t>(parity_per_block, kFecMaxParityShards));
    const uint16_t total_frags = static_cast<uint16_t>(frags.size());

    for (size_t base = 0; base < frags.size(); base += kFecMaxDataShards) {
        size_t k = std::min(kFecMaxDataShards, frags.size() - base);
        if (k < 2) break;

        size_t max_frag_len = 0;
        for (size_t i = 0; i < k; ++i) {
            max_frag_len = std::max(max_frag_len, frags[base + i].size());
        }
        size_t shard_len = 2 + max_frag_len; // 2-byte exact payload length + UDP_VIDEO_FRAG bytes
        if (shard_len > 1400) continue;

        std::vector<std::vector<uint8_t>> padded(k, std::vector<uint8_t>(shard_len, 0));
        std::vector<const uint8_t*> ptrs(k, nullptr);
        for (size_t i = 0; i < k; ++i) {
            uint16_t flen = static_cast<uint16_t>(frags[base + i].size());
            padded[i][0] = static_cast<uint8_t>(flen & 0xFF);
            padded[i][1] = static_cast<uint8_t>((flen >> 8) & 0xFF);
            if (flen > 0) {
                std::memcpy(padded[i].data() + 2, frags[base + i].data(), flen);
            }
            ptrs[i] = padded[i].data();
        }

        std::vector<std::vector<uint8_t>> parity;
        if (!RsFecEncoder::encode_parity(ptrs, shard_len, m, parity)) continue;

        for (uint8_t pi = 0; pi < m; ++pi) {
            ByteWriter w(23 + shard_len);
            w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FEC));
            w.write_u32(frame_id);
            w.write_u8(video_flags);
            w.write_u64(capture_ts_us);
            w.write_u16(total_frags);
            w.write_u16(static_cast<uint16_t>(base));
            w.write_u8(static_cast<uint8_t>(k));
            w.write_u8(pi);
            w.write_u8(m);
            w.write_u16(static_cast<uint16_t>(shard_len));
            w.write_bytes(parity[pi].data(), shard_len);
            out.push_back(std::move(w.data()));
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

VideoReassembler::Slot* VideoReassembler::acquire_slot(uint32_t frame_id,
                                                       uint16_t frag_count,
                                                       uint8_t video_flags,
                                                       uint64_t capture_ts_us) {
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
        target->fec_blocks.clear();
        target->first_rx = now;
        target->last_nack = now;
        target->nack_rounds = 0;
    }

    if (frag_count != target->frag_count) return nullptr;
    return target;
}

void VideoReassembler::try_deliver_slot(Slot* target, std::vector<ReassembledFrame>& out_frames) {
    if (!target || target->received_count != target->frag_count) return;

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

    Slot* target = acquire_slot(frame_id, frag_count, video_flags, capture_ts_us);
    if (!target) return;

    if (!target->present[frag_idx]) {
        target->present[frag_idx] = 1;
        target->frags[frag_idx].assign(r.ptr(), r.ptr() + r.remaining());
        ++target->received_count;
    }

    if (target->received_count < target->frag_count && !target->fec_blocks.empty()) {
        // Attempt RS recovery on the block containing any remaining missing fragments
        for (auto& blk : target->fec_blocks) {
            if (frag_idx >= blk.block_base && frag_idx < blk.block_base + blk.block_k) {
                size_t k = blk.block_k;
                size_t m = blk.parity_count;
                size_t have = 0;
                for (size_t i = 0; i < k; ++i) {
                    if (target->present[blk.block_base + i]) ++have;
                }
                for (size_t p = 0; p < m; ++p) {
                    if (blk.parity_present[p]) ++have;
                }
                if (have >= k) {
                    std::vector<std::vector<uint8_t>> all_shards(k + m, std::vector<uint8_t>(blk.shard_len, 0));
                    std::vector<uint8_t> present(k + m, 0);
                    for (size_t i = 0; i < k; ++i) {
                        size_t gi = blk.block_base + i;
                        if (target->present[gi]) {
                            const auto& raw = target->frags[gi];
                            if (2 + 18 + raw.size() <= blk.shard_len) {
                                uint16_t wire_len = static_cast<uint16_t>(18 + raw.size());
                                all_shards[i][0] = static_cast<uint8_t>(wire_len & 0xFF);
                                all_shards[i][1] = static_cast<uint8_t>((wire_len >> 8) & 0xFF);
                                // Reconstruct exact 18-byte UDP_VIDEO_FRAG header for GF alignment
                                ByteWriter hw(18);
                                hw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FRAG));
                                hw.write_u32(target->frame_id);
                                hw.write_u16(static_cast<uint16_t>(gi));
                                hw.write_u16(target->frag_count);
                                hw.write_u8(target->video_flags);
                                hw.write_u64(target->capture_ts_us);
                                std::memcpy(all_shards[i].data() + 2, hw.data().data(), 18);
                                if (!raw.empty()) {
                                    std::memcpy(all_shards[i].data() + 20, raw.data(), raw.size());
                                }
                                present[i] = 1;
                            }
                        }
                    }
                    for (size_t p = 0; p < m; ++p) {
                        if (blk.parity_present[p]) {
                            all_shards[k + p] = blk.parity_shards[p];
                            present[k + p] = 1;
                        }
                    }
                    if (RsFecDecoder::recover(k, m, blk.shard_len, all_shards, present)) {
                        for (size_t i = 0; i < k; ++i) {
                            size_t gi = blk.block_base + i;
                            if (!target->present[gi] && present[i]) {
                                uint16_t wire_len = static_cast<uint16_t>(all_shards[i][0]) |
                                                    (static_cast<uint16_t>(all_shards[i][1]) << 8);
                                if (wire_len >= 18 && 2u + wire_len <= blk.shard_len) {
                                    target->frags[gi].assign(all_shards[i].data() + 20,
                                                             all_shards[i].data() + 2 + wire_len);
                                    target->present[gi] = 1;
                                    ++target->received_count;
                                    ++fec_recovered_;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    try_deliver_slot(target, out_frames);
}

void VideoReassembler::push_fec_packet(const uint8_t* payload, size_t len,
                                       std::vector<ReassembledFrame>& out_frames) {
    if (len < 23) return;
    ByteReader r(payload, len);
    uint8_t msg_type = r.read_u8();
    if (msg_type != static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FEC)) return;

    uint32_t frame_id = r.read_u32();
    uint8_t video_flags = r.read_u8();
    uint64_t capture_ts_us = r.read_u64();
    uint16_t total_frags = r.read_u16();
    uint16_t block_base = r.read_u16();
    uint8_t block_k = r.read_u8();
    uint8_t parity_idx = r.read_u8();
    uint8_t parity_count = r.read_u8();
    uint16_t shard_len = r.read_u16();
    if (!r.ok() || total_frags == 0 || total_frags > 4096 ||
        block_k < 2 || block_k > kFecMaxDataShards ||
        parity_count == 0 || parity_count > kFecMaxParityShards ||
        parity_idx >= parity_count || shard_len < 20 || r.remaining() < shard_len ||
        static_cast<size_t>(block_base) + block_k > total_frags) {
        return;
    }

    if (has_delivered_ && static_cast<int32_t>(frame_id - last_delivered_frame_) <= 0) {
        return;
    }

    Slot* target = acquire_slot(frame_id, total_frags, video_flags, capture_ts_us);
    if (!target) return;

    FecBlockState* blk = nullptr;
    for (auto& existing : target->fec_blocks) {
        if (existing.block_base == block_base) {
            blk = &existing;
            break;
        }
    }
    if (!blk) {
        target->fec_blocks.push_back(FecBlockState{});
        blk = &target->fec_blocks.back();
        blk->block_base = block_base;
        blk->block_k = block_k;
        blk->parity_count = parity_count;
        blk->shard_len = shard_len;
        blk->parity_shards.assign(parity_count, {});
        blk->parity_present.assign(parity_count, 0);
    }

    if (blk->block_k != block_k || blk->parity_count != parity_count || blk->shard_len != shard_len) {
        return;
    }

    if (!blk->parity_present[parity_idx]) {
        blk->parity_present[parity_idx] = 1;
        blk->parity_shards[parity_idx].assign(r.ptr(), r.ptr() + shard_len);
    }

    size_t missing_data = 0;
    size_t have_total = 0;
    for (size_t i = 0; i < block_k; ++i) {
        if (target->present[block_base + i]) ++have_total;
        else ++missing_data;
    }
    if (missing_data == 0) return;

    for (size_t p = 0; p < parity_count; ++p) {
        if (blk->parity_present[p]) ++have_total;
    }
    if (have_total < block_k) return;

    std::vector<std::vector<uint8_t>> all_shards(static_cast<size_t>(block_k) + parity_count,
                                                 std::vector<uint8_t>(shard_len, 0));
    std::vector<uint8_t> present(static_cast<size_t>(block_k) + parity_count, 0);

    for (size_t i = 0; i < block_k; ++i) {
        size_t gi = block_base + i;
        if (target->present[gi]) {
            const auto& raw = target->frags[gi];
            if (2 + 18 + raw.size() > shard_len) return;
            uint16_t wire_len = static_cast<uint16_t>(18 + raw.size());
            all_shards[i][0] = static_cast<uint8_t>(wire_len & 0xFF);
            all_shards[i][1] = static_cast<uint8_t>((wire_len >> 8) & 0xFF);
            ByteWriter hw(18);
            hw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FRAG));
            hw.write_u32(target->frame_id);
            hw.write_u16(static_cast<uint16_t>(gi));
            hw.write_u16(target->frag_count);
            hw.write_u8(target->video_flags);
            hw.write_u64(target->capture_ts_us);
            std::memcpy(all_shards[i].data() + 2, hw.data().data(), 18);
            if (!raw.empty()) {
                std::memcpy(all_shards[i].data() + 20, raw.data(), raw.size());
            }
            present[i] = 1;
        }
    }
    for (size_t p = 0; p < parity_count; ++p) {
        if (blk->parity_present[p]) {
            all_shards[block_k + p] = blk->parity_shards[p];
            present[block_k + p] = 1;
        }
    }

    if (RsFecDecoder::recover(block_k, parity_count, shard_len, all_shards, present)) {
        for (size_t i = 0; i < block_k; ++i) {
            size_t gi = block_base + i;
            if (!target->present[gi] && present[i]) {
                uint16_t wire_len = static_cast<uint16_t>(all_shards[i][0]) |
                                    (static_cast<uint16_t>(all_shards[i][1]) << 8);
                if (wire_len >= 18 && 2u + wire_len <= shard_len) {
                    target->frags[gi].assign(all_shards[i].data() + 20,
                                             all_shards[i].data() + 2 + wire_len);
                    target->present[gi] = 1;
                    ++target->received_count;
                    ++fec_recovered_;
                }
            }
        }
        try_deliver_slot(target, out_frames);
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
