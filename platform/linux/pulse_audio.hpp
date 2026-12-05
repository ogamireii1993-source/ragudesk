#pragma once

#include "../interfaces.hpp"

#include <pulse/simple.h>
#include <string>

namespace novadesk {

class PulseAudioCapture : public IAudioCapture {
public:
    PulseAudioCapture() = default;
    ~PulseAudioCapture() override;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) override;
    bool read_frames(int16_t* pcm_out, size_t frame_count) override;
    void close() override;

private:
    pa_simple* pa_ = nullptr;
    uint8_t channels_ = 2;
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
