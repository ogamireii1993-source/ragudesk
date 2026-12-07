#pragma once

#include "../interfaces.hpp"

#import <AudioToolbox/AudioToolbox.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace novadesk {

class MacAudioPlayer : public IAudioPlayback {
public:
    MacAudioPlayer() = default;
    ~MacAudioPlayer() override;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) override;
    bool write_frames(const int16_t* pcm_in, size_t frame_count) override;
    void close() override;

private:
    static void aq_output_cb(void* inUserData, AudioQueueRef inAQ, AudioQueueBufferRef inBuffer);

    static constexpr int kNumBuffers = 4;
    static constexpr size_t kChunkFrames = 480; // 10ms @ 48kHz

    AudioQueueRef queue_ = nullptr;
    AudioQueueBufferRef buffers_[kNumBuffers]{};
    uint8_t channels_ = 2;

    std::mutex ring_mu_;
    std::vector<int16_t> ring_;
    size_t read_pos_ = 0;
    size_t write_pos_ = 0;
    size_t count_ = 0;
    std::atomic<bool> active_{false};
};

class MacAudioCapture : public IAudioCapture {
public:
    MacAudioCapture() = default;
    ~MacAudioCapture() override { close(); }
    bool init(uint32_t = 48000, uint8_t = 2) override { return false; }
    bool read_frames(int16_t*, size_t) override { return false; }
    void close() override {}
};

class MacMicCapture : public IMicCapture {
public:
    MacMicCapture() = default;
    ~MacMicCapture() override;

    bool init(uint32_t sample_rate = 48000, uint8_t channels = 1) override;
    bool read_frames(int16_t* pcm_out, size_t frame_count) override;
    void close() override;

private:
    static void aq_input_cb(void* inUserData,
                            AudioQueueRef inAQ,
                            AudioQueueBufferRef inBuffer,
                            const AudioTimeStamp* inStartTime,
                            UInt32 inNumPackets,
                            const AudioStreamPacketDescription* inPacketDesc);

    static constexpr int kNumBuffers = 4;
    static constexpr size_t kChunkFrames = 480; // 10ms @ 48kHz

    AudioQueueRef queue_ = nullptr;
    AudioQueueBufferRef buffers_[kNumBuffers]{};
    uint8_t channels_ = 1;

    std::mutex ring_mu_;
    std::condition_variable ring_cv_;
    std::vector<int16_t> ring_;
    size_t read_pos_ = 0;
    size_t write_pos_ = 0;
    size_t count_ = 0;
    std::atomic<bool> active_{false};
};

} // namespace novadesk
