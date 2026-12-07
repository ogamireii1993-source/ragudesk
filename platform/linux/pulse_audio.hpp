#pragma once

#include "../interfaces.hpp"

#include <atomic>
#include <mutex>
#include <pulse/simple.h>
#include <string>
#include <vector>

namespace novadesk {

class PulseAudioCapture : public IAudioCapture {
public:
    PulseAudioCapture() = default;
    ~PulseAudioCapture() override;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) override;
    bool read_frames(int16_t* pcm_out, size_t frame_count) override;
    void set_host_speakers_muted(bool muted) override;
    void close() override;

private:
    bool open_stream_locked(const char* source_name);
    void restore_mute_locked();

    std::mutex io_mu_;
    pa_simple* pa_ = nullptr;
    uint32_t sample_rate_ = 48000;
    uint8_t channels_ = 2;
    std::atomic<bool> muted_{false};
    int silent_module_id_ = -1;
    bool sink_mute_fallback_ = false;
    std::string prev_default_sink_;
    std::vector<int> moved_sink_inputs_;
};

class PulseVirtualMicSink : public IMicSink {
public:
    PulseVirtualMicSink() = default;
    ~PulseVirtualMicSink() override;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 1) override;
    bool write_frames(const int16_t* pcm_in, size_t frame_count) override;
    void close() override;

private:
    std::mutex mu_;
    pa_simple* pa_ = nullptr;
    uint8_t channels_ = 1;
    int null_sink_mod_ = -1;
    int remap_src_mod_ = -1;
};

class PulseMicCapture : public IMicCapture {
public:
    PulseMicCapture() = default;
    ~PulseMicCapture() override;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 1) override;
    bool read_frames(int16_t* pcm_out, size_t frame_count) override;
    void close() override;

private:
    pa_simple* pa_ = nullptr;
    uint8_t channels_ = 1;
};

class PulseAudioPlayback : public IAudioPlayback {
public:
    PulseAudioPlayback() = default;
    ~PulseAudioPlayback() override;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) override;
    bool write_frames(const int16_t* pcm_in, size_t frame_count) override;
    void close() override;

private:
    pa_simple* pa_ = nullptr;
    uint8_t channels_ = 2;
};

} // namespace novadesk
