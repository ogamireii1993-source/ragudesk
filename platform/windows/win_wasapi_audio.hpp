#pragma once

#include "../interfaces.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace novadesk {

class WinWasapiCapture : public IAudioCapture {
public:
    WinWasapiCapture();
    ~WinWasapiCapture() override;

    WinWasapiCapture(const WinWasapiCapture&) = delete;
    WinWasapiCapture& operator=(const WinWasapiCapture&) = delete;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) override;
    bool read_frames(int16_t* pcm_out, size_t frame_count) override;
    void set_host_speakers_muted(bool muted) override;
    void close() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class WinWasapiPlayback : public IAudioPlayback {
public:
    WinWasapiPlayback();
    ~WinWasapiPlayback() override;

    WinWasapiPlayback(const WinWasapiPlayback&) = delete;
    WinWasapiPlayback& operator=(const WinWasapiPlayback&) = delete;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) override;
    bool write_frames(const int16_t* pcm_in, size_t frame_count) override;
    void close() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class WinDualSenseHapticAudio {
public:
    WinDualSenseHapticAudio();
    ~WinDualSenseHapticAudio();

    WinDualSenseHapticAudio(const WinDualSenseHapticAudio&) = delete;
    WinDualSenseHapticAudio& operator=(const WinDualSenseHapticAudio&) = delete;

    bool open(const std::string& preferred_hint = "");
    bool write_frames_4ch(const int16_t* pcm_4ch, size_t frames);
    void close();
    bool is_open() const;
    std::string device_name() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
