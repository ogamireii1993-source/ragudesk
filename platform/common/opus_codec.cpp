#include "opus_codec.hpp"

#ifdef RAGUDESK_HAVE_OPUS
#include <opus/opus.h>
#endif

#include <algorithm>

namespace novadesk {

bool OpusAudioEncoder::is_compiled() {
#ifdef RAGUDESK_HAVE_OPUS
    return true;
#else
    return false;
#endif
}

OpusAudioEncoder::~OpusAudioEncoder() {
    close();
}

bool OpusAudioEncoder::init(uint32_t sample_rate, uint8_t channels, uint32_t bitrate_kbps, bool voice_mode) {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (enc_) {
        opus_encoder_destroy(enc_);
        enc_ = nullptr;
    }
    if (channels != 1 && channels != 2) return false;
    if (sample_rate != 48000 && sample_rate != 24000 && sample_rate != 16000 && sample_rate != 12000 && sample_rate != 8000) {
        return false;
    }

    int err = 0;
    int app = voice_mode ? OPUS_APPLICATION_VOIP : OPUS_APPLICATION_RESTRICTED_LOWDELAY;
    enc_ = opus_encoder_create(static_cast<opus_int32>(sample_rate), channels, app, &err);
    if (!enc_ || err != OPUS_OK) {
        if (enc_) {
            opus_encoder_destroy(enc_);
            enc_ = nullptr;
        }
        return false;
    }

    sample_rate_ = sample_rate;
    channels_ = channels;
    opus_int32 bps = static_cast<opus_int32>(std::clamp<uint32_t>(bitrate_kbps, 24u, 510u) * 1000u);
    opus_encoder_ctl(enc_, OPUS_SET_BITRATE(bps));
    opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(5));
    opus_encoder_ctl(enc_, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(enc_, OPUS_SET_DTX(voice_mode ? 1 : 0));
    return true;
#else
    (void)sample_rate;
    (void)channels;
    (void)bitrate_kbps;
    (void)voice_mode;
    return false;
#endif
}

bool OpusAudioEncoder::set_bitrate(uint32_t bitrate_kbps) {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (!enc_) return false;
    opus_int32 bps = static_cast<opus_int32>(std::clamp<uint32_t>(bitrate_kbps, 24u, 510u) * 1000u);
    return opus_encoder_ctl(enc_, OPUS_SET_BITRATE(bps)) == OPUS_OK;
#else
    (void)bitrate_kbps;
    return false;
#endif
}

bool OpusAudioEncoder::encode(const int16_t* pcm_in, size_t frame_count, std::vector<uint8_t>& out_packet) {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (!enc_ || !pcm_in || frame_count == 0) return false;
    out_packet.resize(1500);
    int n = opus_encode(enc_, pcm_in, static_cast<int>(frame_count),
                        out_packet.data(), static_cast<opus_int32>(out_packet.size()));
    if (n <= 0) {
        out_packet.clear();
        return false;
    }
    out_packet.resize(static_cast<size_t>(n));
    return true;
#else
    (void)pcm_in;
    (void)frame_count;
    (void)out_packet;
    return false;
#endif
}

void OpusAudioEncoder::close() {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (enc_) {
        opus_encoder_destroy(enc_);
        enc_ = nullptr;
    }
#endif
}

// ============================================================================
// OpusAudioDecoder
// ============================================================================
bool OpusAudioDecoder::is_compiled() {
#ifdef RAGUDESK_HAVE_OPUS
    return true;
#else
    return false;
#endif
}

OpusAudioDecoder::~OpusAudioDecoder() {
    close();
}

bool OpusAudioDecoder::init(uint32_t sample_rate, uint8_t channels) {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (dec_) {
        opus_decoder_destroy(dec_);
        dec_ = nullptr;
    }
    if (channels != 1 && channels != 2) return false;
    int err = 0;
    dec_ = opus_decoder_create(static_cast<opus_int32>(sample_rate), channels, &err);
    if (!dec_ || err != OPUS_OK) {
        if (dec_) {
            opus_decoder_destroy(dec_);
            dec_ = nullptr;
        }
        return false;
    }
    sample_rate_ = sample_rate;
    channels_ = channels;
    return true;
#else
    (void)sample_rate;
    (void)channels;
    return false;
#endif
}

bool OpusAudioDecoder::decode(const uint8_t* data, size_t len, size_t frame_count, std::vector<int16_t>& out_pcm) {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (!dec_ || !data || len == 0 || frame_count == 0) return false;
    out_pcm.resize(frame_count * channels_);
    int samples = opus_decode(dec_, data, static_cast<opus_int32>(len),
                              out_pcm.data(), static_cast<int>(frame_count), 0);
    if (samples <= 0) {
        out_pcm.clear();
        return false;
    }
    out_pcm.resize(static_cast<size_t>(samples) * channels_);
    return true;
#else
    (void)data;
    (void)len;
    (void)frame_count;
    (void)out_pcm;
    return false;
#endif
}

bool OpusAudioDecoder::decode_plc(size_t frame_count, std::vector<int16_t>& out_pcm) {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (!dec_ || frame_count == 0) return false;
    out_pcm.resize(frame_count * channels_);
    int samples = opus_decode(dec_, nullptr, 0, out_pcm.data(), static_cast<int>(frame_count), 0);
    if (samples <= 0) {
        out_pcm.clear();
        return false;
    }
    out_pcm.resize(static_cast<size_t>(samples) * channels_);
    return true;
#else
    (void)frame_count;
    (void)out_pcm;
    return false;
#endif
}

void OpusAudioDecoder::close() {
    std::lock_guard<std::mutex> lk(mu_);
#ifdef RAGUDESK_HAVE_OPUS
    if (dec_) {
        opus_decoder_destroy(dec_);
        dec_ = nullptr;
    }
#endif
}

} // namespace novadesk
