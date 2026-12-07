#include "mac_audio.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace novadesk {

MacAudioPlayer::~MacAudioPlayer() {
    close();
}

bool MacAudioPlayer::init(uint32_t sample_rate, uint8_t channels) {
    close();
    channels_ = channels;

    AudioStreamBasicDescription fmt{};
    fmt.mSampleRate = sample_rate;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    fmt.mBitsPerChannel = 16;
    fmt.mChannelsPerFrame = channels;
    fmt.mBytesPerFrame = channels * sizeof(int16_t);
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerPacket = fmt.mBytesPerFrame;

    OSStatus st = AudioQueueNewOutput(&fmt, &MacAudioPlayer::aq_output_cb, this,
                                      nullptr, nullptr, 0, &queue_);
    if (st != noErr || !queue_) return false;

    // 100ms ring capacity
    ring_.assign((sample_rate / 10) * channels_, 0);
    read_pos_ = 0;
    write_pos_ = 0;
    count_ = 0;
    active_ = true;

    UInt32 buf_bytes = static_cast<UInt32>(kChunkFrames * channels_ * sizeof(int16_t));
    for (int i = 0; i < kNumBuffers; ++i) {
        if (AudioQueueAllocateBuffer(queue_, buf_bytes, &buffers_[i]) != noErr) {
            close();
            return false;
        }
        buffers_[i]->mAudioDataByteSize = buf_bytes;
        std::memset(buffers_[i]->mAudioData, 0, buf_bytes);
        AudioQueueEnqueueBuffer(queue_, buffers_[i], 0, nullptr);
    }

    if (AudioQueueStart(queue_, nullptr) != noErr) {
        close();
        return false;
    }
    return true;
}

bool MacAudioPlayer::write_frames(const int16_t* pcm_in, size_t frame_count) {
    if (!active_ || !pcm_in || frame_count == 0) return false;
    std::lock_guard<std::mutex> lk(ring_mu_);
    if (!active_ || ring_.empty()) return false;

    size_t ch = std::max<size_t>(1, channels_);
    size_t cap = (ring_.size() / ch) * ch;
    if (cap == 0) return false;

    size_t samples = frame_count * ch;
    if (samples > cap) {
        pcm_in += (samples - cap);
        samples = cap;
    }
    if (count_ + samples > cap) {
        size_t overflow = count_ + samples - cap;
        size_t drop_frames = (overflow + ch - 1) / ch;
        size_t drop_samples = std::min(count_, drop_frames * ch);
        read_pos_ = (read_pos_ + drop_samples) % ring_.size();
        count_ -= drop_samples;
    }
    for (size_t i = 0; i < samples; ++i) {
        ring_[write_pos_] = pcm_in[i];
        write_pos_ = (write_pos_ + 1) % ring_.size();
        ++count_;
    }
    return true;
}

void MacAudioPlayer::aq_output_cb(void* inUserData, AudioQueueRef inAQ, AudioQueueBufferRef inBuffer) {
    auto* self = static_cast<MacAudioPlayer*>(inUserData);
    if (!self->active_) return;

    size_t want_samples = kChunkFrames * self->channels_;
    auto* out = static_cast<int16_t*>(inBuffer->mAudioData);

    {
        std::lock_guard<std::mutex> lk(self->ring_mu_);
        if (self->ring_.empty()) {
            std::memset(out, 0, want_samples * sizeof(int16_t));
        } else {
            size_t take = std::min(want_samples, self->count_);
            for (size_t i = 0; i < take; ++i) {
                out[i] = self->ring_[self->read_pos_];
                self->read_pos_ = (self->read_pos_ + 1) % self->ring_.size();
            }
            self->count_ -= take;
            if (take < want_samples) {
                std::memset(out + take, 0, (want_samples - take) * sizeof(int16_t));
            }
        }
    }

    inBuffer->mAudioDataByteSize = static_cast<UInt32>(want_samples * sizeof(int16_t));
    AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, nullptr);
}

void MacAudioPlayer::close() {
    active_ = false;
    if (queue_) {
        AudioQueueStop(queue_, true);
        AudioQueueDispose(queue_, true);
        queue_ = nullptr;
    }
    std::lock_guard<std::mutex> lk(ring_mu_);
    ring_.clear();
    read_pos_ = 0;
    write_pos_ = 0;
    count_ = 0;
}

MacMicCapture::~MacMicCapture() {
    close();
}

bool MacMicCapture::init(uint32_t sample_rate, uint8_t channels) {
    close();
    channels_ = channels ? channels : 1;

    AudioStreamBasicDescription fmt{};
    fmt.mSampleRate = sample_rate;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    fmt.mBitsPerChannel = 16;
    fmt.mChannelsPerFrame = channels_;
    fmt.mBytesPerFrame = channels_ * sizeof(int16_t);
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerPacket = fmt.mBytesPerFrame;

    OSStatus st = AudioQueueNewInput(&fmt, &MacMicCapture::aq_input_cb, this,
                                     nullptr, nullptr, 0, &queue_);
    if (st != noErr || !queue_) return false;

    {
        std::lock_guard<std::mutex> lk(ring_mu_);
        ring_.assign((sample_rate / 10) * channels_, 0);
        read_pos_ = 0;
        write_pos_ = 0;
        count_ = 0;
    }
    active_ = true;

    UInt32 buf_bytes = static_cast<UInt32>(kChunkFrames * channels_ * sizeof(int16_t));
    for (int i = 0; i < kNumBuffers; ++i) {
        if (AudioQueueAllocateBuffer(queue_, buf_bytes, &buffers_[i]) != noErr) {
            close();
            return false;
        }
        AudioQueueEnqueueBuffer(queue_, buffers_[i], 0, nullptr);
    }

    if (AudioQueueStart(queue_, nullptr) != noErr) {
        close();
        return false;
    }
    return true;
}

void MacMicCapture::aq_input_cb(void* inUserData,
                                AudioQueueRef inAQ,
                                AudioQueueBufferRef inBuffer,
                                const AudioTimeStamp*,
                                UInt32,
                                const AudioStreamPacketDescription*) {
    auto* self = static_cast<MacMicCapture*>(inUserData);
    if (!self->active_.load(std::memory_order_relaxed)) return;

    size_t n_samples = inBuffer->mAudioDataByteSize / sizeof(int16_t);
    const auto* pcm = static_cast<const int16_t*>(inBuffer->mAudioData);
    if (pcm && n_samples > 0) {
        std::lock_guard<std::mutex> lk(self->ring_mu_);
        if (!self->ring_.empty()) {
            size_t cap = self->ring_.size();
            if (n_samples > cap) {
                pcm += (n_samples - cap);
                n_samples = cap;
            }
            if (self->count_ + n_samples > cap) {
                size_t drop = (self->count_ + n_samples) - cap;
                self->read_pos_ = (self->read_pos_ + drop) % cap;
                self->count_ -= drop;
            }
            for (size_t i = 0; i < n_samples; ++i) {
                self->ring_[self->write_pos_] = pcm[i];
                self->write_pos_ = (self->write_pos_ + 1) % cap;
                ++self->count_;
            }
            self->ring_cv_.notify_one();
        }
    }
    if (self->active_.load(std::memory_order_relaxed)) {
        AudioQueueEnqueueBuffer(inAQ, inBuffer, 0, nullptr);
    }
}

bool MacMicCapture::read_frames(int16_t* pcm_out, size_t frame_count) {
    if (!active_.load(std::memory_order_relaxed) || !pcm_out || frame_count == 0) return false;
    size_t want_samples = frame_count * std::max<uint8_t>(1, channels_);
    std::unique_lock<std::mutex> lk(ring_mu_);
    ring_cv_.wait_for(lk, std::chrono::milliseconds(30), [&]() {
        return !active_.load(std::memory_order_relaxed) || count_ >= want_samples;
    });
    if (!active_.load(std::memory_order_relaxed) || count_ < want_samples || ring_.empty()) {
        return false;
    }
    size_t cap = ring_.size();
    for (size_t i = 0; i < want_samples; ++i) {
        pcm_out[i] = ring_[read_pos_];
        read_pos_ = (read_pos_ + 1) % cap;
    }
    count_ -= want_samples;
    return true;
}

void MacMicCapture::close() {
    active_ = false;
    ring_cv_.notify_all();
    if (queue_) {
        AudioQueueStop(queue_, true);
        AudioQueueDispose(queue_, true);
        queue_ = nullptr;
    }
    std::lock_guard<std::mutex> lk(ring_mu_);
    ring_.clear();
    read_pos_ = 0;
    write_pos_ = 0;
    count_ = 0;
}

} // namespace novadesk
