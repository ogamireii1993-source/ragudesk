#include "video_transport.hpp"
#include "fec.hpp"

#include <algorithm>
#include <cstring>

namespace novadesk {

void VideoFragmenter::reset() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& entry : ring_) entry = CachedFrame{};
    cursor_ = 0;
}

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

    const size_t budget = std::min<size_t>(parity_per_block, kFecMaxParityShards);
    const size_t full_block = std::min(kFecMaxDataShards, frags.size());
    const uint16_t total_frags = static_cast<uint16_t>(frags.size());

    if (full_block < 2) return out;
    // Distribute the tail across blocks so no isolated fragment is unprotected.
    const size_t blocks = (frags.size() + full_block - 1) / full_block;
    for (size_t block = 0; block < blocks; ++block) {
        const size_t base = block * frags.size() / blocks;
        const size_t k = (block + 1) * frags.size() / blocks - base;
        const auto m = static_cast<uint8_t>((budget * k + full_block - 1) / full_block);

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
    gap_end_frame_ = 0;
    gap_nack_rounds_ = 0;
    next_pli_ = std::chrono::steady_clock::time_point::min();
}

VideoReassembler::Slot* VideoReassembler::acquire_slot(uint32_t frame_id,
                                                       uint16_t frag_count,
                                                       uint8_t video_flags,
                                                       uint64_t capture_ts_us) {
    if (has_delivered_ && static_cast<int32_t>(frame_id - last_delivered_frame_) <= 0) {
        return nullptr; // Late fragment or parity for a superseded frame.
    }

    Slot* target = nullptr;
    for (auto& s : slots_) {
        if (s.active && s.frame_id == frame_id) {
            // Parity reconstructs the exact fragment header. Mixing metadata
            // here could turn a delta into a false random access point.
            if (s.frag_count != frag_count || s.video_flags != video_flags ||
                s.capture_ts_us != capture_ts_us || s.received_count == s.frag_count) {
                return nullptr;
            }
            return &s;
        }
        if (!s.active && !target) target = &s;
    }

    if (!target) {
        // Bound memory and latency under sustained loss. Protect an in-flight
        // keyframe from a flood of much smaller dependent pictures.
        for (auto& s : slots_) {
            if (s.video_flags & kVideoFlagKeyframe) continue;
            if (!target || static_cast<int32_t>(s.frame_id - target->frame_id) < 0) target = &s;
        }
        if (!target) {
            if (!(video_flags & kVideoFlagKeyframe)) return nullptr;
            target = &slots_[0];
            for (auto& s : slots_) {
                if (static_cast<int32_t>(s.frame_id - target->frame_id) < 0) target = &s;
            }
        }
        ++frames_dropped_;
        waiting_for_idr_ = true;
    }

    target->active = true;
    target->frame_id = frame_id;
    target->video_flags = video_flags;
    target->capture_ts_us = capture_ts_us;
    target->frag_count = frag_count;
    target->received_count = 0;
    target->frags.assign(frag_count, {});
    target->present.assign(frag_count, 0);
    target->fec_blocks.clear();
    target->first_rx = std::chrono::steady_clock::now();
    target->last_nack = target->first_rx;
    target->nack_rounds = 0;
    return target;
}

void VideoReassembler::try_deliver_slot(Slot* target, std::vector<ReassembledFrame>& out_frames) {
    // A complete UDP frame is not necessarily decodable. Let only a keyframe
    // cut across a gap. Once repaired, release the entire contiguous suffix
    // immediately so the decoder can catch up without extra buffering.
    while (target && target->received_count == target->frag_count) {
        const VideoCodec codec = video_codec_from_flags(target->video_flags);
        if (!(target->video_flags & kVideoFlagKeyframe)) {
            if (!has_delivered_ || waiting_for_idr_ || target->frame_id != last_delivered_frame_ + 1u) return;
            if (codec != last_codec_) {
                waiting_for_idr_ = true;
                return;
            }
        }

        size_t total_bytes = 0;
        for (const auto& f : target->frags) total_bytes += f.size();
        auto& rf = out_frames.emplace_back();
        rf.frame_id = target->frame_id;
        rf.video_flags = target->video_flags;
        rf.capture_ts_us = target->capture_ts_us;
        rf.data.reserve(total_bytes);
        for (const auto& f : target->frags) {
            rf.data.insert(rf.data.end(), f.begin(), f.end());
        }

        ++frames_completed_;
        last_delivered_frame_ = rf.frame_id;
        last_codec_ = codec;
        has_delivered_ = true;
        waiting_for_idr_ = false;
        // A partial repair must not restart the retry timer for the same burst.
        if ((rf.video_flags & kVideoFlagKeyframe) || rf.frame_id == gap_end_frame_) {
            gap_nack_rounds_ = 0;
        }
        target = nullptr;
        for (auto& s : slots_) {
            if (!s.active) continue;
            if (static_cast<int32_t>(s.frame_id - rf.frame_id) <= 0) {
                if (s.frame_id != rf.frame_id) ++frames_dropped_;
                s.active = false;
            } else if (s.frame_id == rf.frame_id + 1u) {
                target = &s;
            }
        }
    }
}

void VideoReassembler::push_fragment(const uint8_t* payload, size_t len,
                                     std::vector<ReassembledFrame>& out_frames) {
    // 1 (type) + 4 (frame_id) + 2 (idx) + 2 (count) + 1 (flags) + 8 (ts) = 18 bytes header
    if (len <= 18 || len > 18 + kUdpFragPayload) return;
    ByteReader r(payload, len);
    uint8_t msg_type = r.read_u8();
    if (msg_type != static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FRAG)) return;

    uint32_t frame_id = r.read_u32();
    uint16_t frag_idx = r.read_u16();
    uint16_t frag_count = r.read_u16();
    uint8_t video_flags = r.read_u8();
    uint64_t capture_ts_us = r.read_u64();
    if (!r.ok() || frag_count == 0 || frag_count > 4096 || frag_idx >= frag_count) return;

    if (frag_idx + 1 < frag_count && r.remaining() != kUdpFragPayload) return;

    Slot* target = acquire_slot(frame_id, frag_count, video_flags, capture_ts_us);
    if (!target) return;

    if (target->present[frag_idx]) return;
    target->present[frag_idx] = 1;
    target->frags[frag_idx].assign(r.ptr(), r.ptr() + r.remaining());
    ++target->received_count;

    if (target->received_count < target->frag_count) {
        for (const auto& blk : target->fec_blocks) {
            if (frag_idx >= blk.block_base && frag_idx < blk.block_base + blk.block_k) {
                try_recover_block(*target, blk);
                break;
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
        parity_idx >= parity_count || shard_len != 20 + kUdpFragPayload || r.remaining() != shard_len ||
        static_cast<size_t>(block_base) + block_k > total_frags) {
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

    if (blk->parity_present[parity_idx]) return;
    blk->parity_present[parity_idx] = 1;
    blk->parity_shards[parity_idx].assign(r.ptr(), r.ptr() + shard_len);
    try_recover_block(*target, *blk);
    try_deliver_slot(target, out_frames);
}

// Parity may arrive before the data. Both paths must validate the same
// recovered bytes before substituting them for a missing fragment.
void VideoReassembler::try_recover_block(Slot& slot, const FecBlockState& block) {
    const auto block_base = block.block_base;
    const auto block_k = block.block_k;
    const auto parity_count = block.parity_count;
    const auto shard_len = block.shard_len;
    size_t missing_data = 0;
    size_t have_total = 0;
    for (size_t i = 0; i < block_k; ++i) {
        if (slot.present[block_base + i]) ++have_total;
        else ++missing_data;
    }
    if (missing_data == 0) return;

    for (size_t p = 0; p < parity_count; ++p) {
        if (block.parity_present[p]) ++have_total;
    }
    if (have_total < block_k) return;

    std::vector<std::vector<uint8_t>> all_shards(static_cast<size_t>(block_k) + parity_count,
                                                 std::vector<uint8_t>(shard_len, 0));
    std::vector<uint8_t> present(static_cast<size_t>(block_k) + parity_count, 0);

    for (size_t i = 0; i < block_k; ++i) {
        size_t gi = block_base + i;
        if (slot.present[gi]) {
            const auto& raw = slot.frags[gi];
            if (2 + 18 + raw.size() > shard_len) return;
            uint16_t wire_len = static_cast<uint16_t>(18 + raw.size());
            all_shards[i][0] = static_cast<uint8_t>(wire_len & 0xFF);
            all_shards[i][1] = static_cast<uint8_t>((wire_len >> 8) & 0xFF);
            ByteWriter hw(18);
            hw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FRAG));
            hw.write_u32(slot.frame_id);
            hw.write_u16(static_cast<uint16_t>(gi));
            hw.write_u16(slot.frag_count);
            hw.write_u8(slot.video_flags);
            hw.write_u64(slot.capture_ts_us);
            std::memcpy(all_shards[i].data() + 2, hw.data().data(), 18);
            if (!raw.empty()) {
                std::memcpy(all_shards[i].data() + 20, raw.data(), raw.size());
            }
            present[i] = 1;
        }
    }
    for (size_t p = 0; p < parity_count; ++p) {
        if (block.parity_present[p]) {
            all_shards[block_k + p] = block.parity_shards[p];
            present[block_k + p] = 1;
        }
    }

    if (!RsFecDecoder::recover(block_k, parity_count, shard_len, all_shards, present)) return;
    for (size_t i = 0; i < block_k; ++i) {
        const size_t gi = block_base + i;
        if (slot.present[gi] || !present[i]) continue;
        ByteReader recovered(all_shards[i]);
        const uint16_t wire_len = recovered.read_u16();
        if (wire_len <= 18 || wire_len > recovered.remaining() ||
            (gi + 1 < slot.frag_count && wire_len != 18 + kUdpFragPayload) ||
            recovered.read_u8() != static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_FRAG) ||
            recovered.read_u32() != slot.frame_id || recovered.read_u16() != gi ||
            recovered.read_u16() != slot.frag_count || recovered.read_u8() != slot.video_flags ||
            recovered.read_u64() != slot.capture_ts_us || !recovered.ok()) {
            continue; // Invalid parity. Leave the fragment eligible for retransmission.
        }
        slot.frags[gi].assign(recovered.ptr(), recovered.ptr() + wire_len - 18);
        slot.present[gi] = 1;
        ++slot.received_count;
        ++fec_recovered_;
    }
}

void VideoReassembler::poll_maintenance(std::vector<NackRequest>& out_nacks, bool& request_pli,
                                        std::chrono::steady_clock::time_point now) {
    using namespace std::chrono_literals;
    out_nacks.clear();
    request_pli = false;

    auto nack_due = [now](int rounds, auto first_rx, auto last_nack) {
        return (rounds == 0 && now - first_rx >= 4ms) ||
               (rounds == 1 && now - last_nack >= 8ms) ||
               (rounds == 2 && now - last_nack >= 12ms);
    };

    bool buffered[kMaxSlots]{};
    uint32_t free_slots = kMaxSlots;
    bool pending_key = false;
    auto first_delta = now;
    for (auto& s : slots_) {
        if (!s.active) continue;
        const bool key = s.video_flags & kVideoFlagKeyframe;
        if (s.received_count < s.frag_count && now - s.first_rx >= (key ? 65ms : 45ms)) {
            s.active = false;
            ++frames_dropped_;
            waiting_for_idr_ = true;
            continue;
        }
        --free_slots;
        if (key) {
            pending_key = true;
        } else {
            first_delta = std::min(first_delta, s.first_rx);
            const uint32_t offset = s.frame_id - (last_delivered_frame_ + 1u);
            if (offset < kMaxSlots) buffered[offset] = true;
        }
    }

    // Ask for consecutive missing frames in one round trip, stopping at the
    // first buffered frame. No header is available yet, so the sender clips
    // each mask to its cache and normal fragment NACKs fill any tail.
    if (!waiting_for_idr_ && !pending_key && now - first_delta >= 4ms) {
        if (!has_delivered_) {
            waiting_for_idr_ = true; // Joined mid-GOP without a reference.
        } else if (!buffered[0]) {
            if (free_slots == 0 || now - first_delta >= 45ms) {
                ++frames_dropped_;
                waiting_for_idr_ = true;
            } else if (nack_due(gap_nack_rounds_, first_delta, last_gap_nack_)) {
                if (gap_nack_rounds_ == 0) {
                    uint32_t missing = 1;
                    while (missing < free_slots && !buffered[missing]) ++missing;
                    gap_end_frame_ = last_delivered_frame_ + missing;
                }
                // A reply in the middle of a burst can split the remaining holes.
                const auto count = std::min<uint32_t>(gap_end_frame_ - last_delivered_frame_, kMaxSlots);
                for (uint32_t offset = 0; offset < count && free_slots; ++offset) {
                    if (buffered[offset]) continue;
                    out_nacks.push_back(NackRequest{last_delivered_frame_ + 1u + offset, 0, UINT64_MAX});
                    ++nacks_sent_;
                    --free_slots;
                }
                ++gap_nack_rounds_;
                last_gap_nack_ = now;
            }
        }
    }

    for (auto& s : slots_) {
        if (!s.active || s.received_count == s.frag_count) continue;
        if (waiting_for_idr_ && !(s.video_flags & kVideoFlagKeyframe)) continue;
        if (!nack_due(s.nack_rounds, s.first_rx, s.last_nack)) continue;
        s.last_nack = now;
        ++s.nack_rounds;
        for (uint16_t base = 0; base < s.frag_count; base += 64) {
            uint64_t mask = 0;
            uint16_t end = std::min<uint16_t>(s.frag_count, base + 64);
            for (uint16_t idx = base; idx < end; ++idx) {
                if (!s.present[idx]) mask |= (1ULL << (idx - base));
            }
            if (mask != 0) {
                out_nacks.push_back(NackRequest{s.frame_id, base, mask});
                ++nacks_sent_;
            }
        }
    }
    // A lost PLI or a dropped replacement keyframe must not leave the
    // display frozen forever, even if no further packets are received.
    if (waiting_for_idr_ && now >= next_pli_) {
        request_pli = true;
        next_pli_ = now + 300ms;
    }
}

} // namespace novadesk
