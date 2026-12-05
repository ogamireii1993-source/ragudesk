#include "pulse_audio.hpp"

#include <cstdio>
#include <pulse/error.h>

namespace novadesk {

namespace {
std::string detect_monitor_source() {
    FILE* fp = popen("pactl get-default-sink 2>/dev/null", "r");
    if (fp) {
        char buf[256]{};
        if (fgets(buf, sizeof(buf), fp)) {
            std::string sink(buf);
            while (!sink.empty() && (sink.back() == '\n' || sink.back() == '\r')) {
                sink.pop_back();
            }
            pclose(fp);
            if (!sink.empty()) return sink + ".monitor";
        } else {
            pclose(fp);
        }
    }
    return "@DEFAULT_MONITOR@";
}
} // namespace

PulseAudioCapture::~PulseAudioCapture() {
    close();
}

bool PulseAudioCapture::init(uint32_t sample_rate, uint8_t channels) {
    close();
    channels_ = channels;

    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = sample_rate;
    ss.channels = channels;

    // 10ms fragment size
    uint32_t frag_bytes = (sample_rate / 100) * channels * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = frag_bytes * 4;
    attr.fragsize = frag_bytes;
    attr.tlength = static_cast<uint32_t>(-1);
    attr.prebuf = static_cast<uint32_t>(-1);
    attr.minreq = static_cast<uint32_t>(-1);

    std::string src = detect_monitor_source();
    int err = 0;
    pa_ = pa_simple_new(nullptr, "NovaDesk", PA_STREAM_RECORD, src.c_str(),
                        "Desktop Audio Capture", &ss, nullptr, &attr, &err);
    if (!pa_ && src != "@DEFAULT_MONITOR@") {
        pa_ = pa_simple_new(nullptr, "NovaDesk", PA_STREAM_RECORD, "@DEFAULT_MONITOR@",
                            "Desktop Audio Capture", &ss, nullptr, &attr, &err);
    }
    return pa_ != nullptr;
}

bool PulseAudioCapture::read_frames(int16_t* pcm_out, size_t frame_count) {
    if (!pa_ || !pcm_out || frame_count == 0) return false;
    int err = 0;
    size_t bytes = frame_count * channels_ * sizeof(int16_t);
    return pa_simple_read(pa_, pcm_out, bytes, &err) >= 0;
}

void PulseAudioCapture::close() {
    if (pa_) {
        pa_simple_free(pa_);
        pa_ = nullptr;
    }
}

// ============================================================================
// PulseAudioPlayback
// ============================================================================
PulseAudioPlayback::~PulseAudioPlayback() {
    close();
}

bool PulseAudioPlayback::init(uint32_t sample_rate, uint8_t channels) {
    close();
    channels_ = channels;

    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = sample_rate;
    ss.channels = channels;

    uint32_t chunk_bytes = (sample_rate / 100) * channels * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = chunk_bytes * 6;
    attr.tlength = chunk_bytes * 2;
    attr.prebuf = chunk_bytes;
    attr.minreq = chunk_bytes;
    attr.fragsize = static_cast<uint32_t>(-1);

    int err = 0;
    pa_ = pa_simple_new(nullptr, "NovaDesk", PA_STREAM_PLAYBACK, nullptr,
                        "Remote Desktop Audio", &ss, nullptr, &attr, &err);
    return pa_ != nullptr;
}

bool PulseAudioPlayback::write_frames(const int16_t* pcm_in, size_t frame_count) {
    if (!pa_ || !pcm_in || frame_count == 0) return false;
    int err = 0;
    size_t bytes = frame_count * channels_ * sizeof(int16_t);
    return pa_simple_write(pa_, pcm_in, bytes, &err) >= 0;
}

void PulseAudioPlayback::close() {
    if (pa_) {
        pa_simple_free(pa_);
        pa_ = nullptr;
    }
}

} // namespace novadesk
