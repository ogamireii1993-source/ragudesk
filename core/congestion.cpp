#include "congestion.hpp"

#include <algorithm>
#include <cstdlib>

namespace novadesk {

void AdaptiveBitrateController::configure(uint32_t min_kbps, uint32_t max_kbps, uint32_t initial_kbps) {
    min_kbps_ = std::max<uint32_t>(1000, min_kbps);
    max_kbps_ = std::max(min_kbps_, max_kbps);
    target_kbps_ = std::clamp(initial_kbps, min_kbps_, max_kbps_);
}

void AdaptiveBitrateController::reset(uint32_t initial_kbps) {
    target_kbps_ = std::clamp(initial_kbps, min_kbps_, max_kbps_);
    min_rtt_us_ = 0;
    ewma_rtt_us_ = 0;
    jitter_us_ = 0;
    loss_permille_ = 0;
    last_packets_ = 0;
    last_nacks_ = 0;
    last_eval_us_ = 0;
    last_decrease_us_ = 0;
    stable_since_us_ = 0;
}

void AdaptiveBitrateController::on_rtt_sample(uint32_t rtt_us) {
    if (rtt_us == 0) return;
    if (min_rtt_us_ == 0 || rtt_us < min_rtt_us_) {
        min_rtt_us_ = rtt_us;
    } else {
        // Gently track baseline drift (~0.5% decay toward current RTT if elevated)
        min_rtt_us_ = static_cast<uint32_t>(min_rtt_us_ + (rtt_us > min_rtt_us_ ? 1u : 0u));
    }

    if (ewma_rtt_us_ == 0) {
        ewma_rtt_us_ = rtt_us;
        jitter_us_ = 0;
    } else {
        uint32_t diff = (rtt_us > ewma_rtt_us_) ? (rtt_us - ewma_rtt_us_) : (ewma_rtt_us_ - rtt_us);
        jitter_us_ = (jitter_us_ * 7u + diff) / 8u;
        ewma_rtt_us_ = (ewma_rtt_us_ * 7u + rtt_us) / 8u;
    }
}

bool AdaptiveBitrateController::on_tx_stats(uint64_t packets_sent, uint64_t nacks_received, uint64_t now_us) {
    if (last_eval_us_ == 0) {
        last_eval_us_ = now_us;
        stable_since_us_ = now_us;
        last_packets_ = packets_sent;
        last_nacks_ = nacks_received;
        return false;
    }
    if (now_us <= last_eval_us_ || (now_us - last_eval_us_) < 250000ULL) {
        return false;
    }

    uint64_t dp = (packets_sent >= last_packets_) ? (packets_sent - last_packets_) : packets_sent;
    uint64_t dn = (nacks_received >= last_nacks_) ? (nacks_received - last_nacks_) : nacks_received;
    last_packets_ = packets_sent;
    last_nacks_ = nacks_received;
    last_eval_us_ = now_us;

    uint32_t cur_loss_permille = 0;
    if (dp >= 16) {
        cur_loss_permille = static_cast<uint32_t>(std::min<uint64_t>(1000ULL, (dn * 1000ULL) / dp));
        loss_permille_ = (loss_permille_ * 3u + cur_loss_permille) / 4u;
    }

    uint32_t queue_delay_us = (ewma_rtt_us_ > min_rtt_us_) ? (ewma_rtt_us_ - min_rtt_us_) : 0;
    uint32_t prev = target_kbps_;

    bool congested = (loss_permille_ > 15u) || (queue_delay_us > 25000u);
    if (congested) {
        stable_since_us_ = now_us;
        if (last_decrease_us_ == 0 || (now_us - last_decrease_us_) >= 400000ULL) {
            uint32_t next = static_cast<uint32_t>((static_cast<uint64_t>(target_kbps_) * 85ULL) / 100ULL);
            target_kbps_ = std::max(min_kbps_, next);
            last_decrease_us_ = now_us;
        }
        return target_kbps_ != prev;
    }

    bool clean = (loss_permille_ <= 2u) && (queue_delay_us < 8000u);
    if (clean) {
        if (stable_since_us_ == 0) stable_since_us_ = now_us;
        if ((now_us - stable_since_us_) >= 1500000ULL && target_kbps_ < max_kbps_) {
            uint32_t step = std::max<uint32_t>(500u, (target_kbps_ * 5u) / 100u);
            target_kbps_ = std::min(max_kbps_, target_kbps_ + step);
            stable_since_us_ = now_us;
        }
    } else {
        stable_since_us_ = now_us;
    }

    return target_kbps_ != prev;
}

uint8_t AdaptiveBitrateController::recommended_fec_parity(size_t frag_count, FecMode mode) const {
    if (mode == FecMode::OFF || frag_count < 2 || frag_count > 64) return 0;

    if (mode == FecMode::STRONG) {
        size_t p = std::max<size_t>(2, (frag_count + 4) / 5); // ~20% redundancy
        return static_cast<uint8_t>(std::min<size_t>(16, p));
    }

    // FecMode::AUTO -> 0% overhead on clean LAN; activates dynamically under loss >= 0.5%
    if (loss_permille_ < 5u) return 0;
    size_t pct = (loss_permille_ >= 40u) ? 20u : (loss_permille_ >= 15u ? 12u : 8u);
    size_t p = std::max<size_t>(1, (frag_count * pct + 99u) / 100u);
    return static_cast<uint8_t>(std::min<size_t>(16, p));
}

} // namespace novadesk
