#pragma once

#include "protocol.hpp"

#include <cstdint>

namespace novadesk {

// Hybrid delay + loss-based Adaptive Bitrate & Dynamic FEC policy controller.
class AdaptiveBitrateController {
public:
    void configure(uint32_t min_kbps, uint32_t max_kbps, uint32_t initial_kbps);
    void reset(uint32_t initial_kbps);

    void on_rtt_sample(uint32_t rtt_us);
    // Evaluates cumulative tx packets & NACK retransmissions; returns true if target bitrate changed.
    bool on_tx_stats(uint64_t packets_sent, uint64_t nacks_received, uint64_t now_us);

    uint8_t recommended_fec_parity(size_t frag_count, FecMode mode) const;

    uint32_t target_kbps() const { return target_kbps_; }
    uint32_t min_rtt_us() const { return min_rtt_us_; }
    uint32_t ewma_rtt_us() const { return ewma_rtt_us_; }
    uint32_t jitter_us() const { return jitter_us_; }
    uint32_t loss_permille() const { return loss_permille_; }

private:
    uint32_t min_kbps_ = 2000;
    uint32_t max_kbps_ = 150000;
    uint32_t target_kbps_ = 15000;

    uint32_t min_rtt_us_ = 0;
    uint32_t ewma_rtt_us_ = 0;
    uint32_t fresh_rtt_us_ = 0;
    uint32_t jitter_us_ = 0;
    uint32_t loss_permille_ = 0;

    uint64_t last_packets_ = 0;
    uint64_t last_nacks_ = 0;
    uint64_t last_eval_us_ = 0;
    uint64_t last_decrease_us_ = 0;
    uint64_t stable_since_us_ = 0;
};

} // namespace novadesk
