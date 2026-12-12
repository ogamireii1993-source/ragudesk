#pragma once

#include "../core/gamepad_protocol.hpp"
#include "../core/protocol.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace novadesk {

struct CapturedFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint64_t capture_ts_us = 0;
    const uint8_t* bgra_data = nullptr; // Valid until next capture_frame() call
    // Optional zero-copy DMA-BUF descriptor (Linux Wayland PipeWire -> Vulkan)
    int dmabuf_fd = -1;
    uint32_t drm_format = 0;
    uint64_t drm_modifier = 0;
    uint32_t dmabuf_offset = 0;
    uint32_t dmabuf_stride = 0;
    uint32_t dmabuf_size = 0;
    // Optional native image (CVPixelBufferRef on macOS). The capture backend
    // owns it until the next capture_frame(), just like bgra_data.
    void* native_pixel_buffer = nullptr;
};

struct VideoEncodeConfig {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 60;
    uint32_t bitrate_kbps = 15000;
    VideoCodec codec = VideoCodec::H264;
    bool prefer_hw = true;
    ChromaFormat chroma = ChromaFormat::YUV420;
    ColorDepth color_depth = ColorDepth::BIT8_SDR;
    EncoderBackendPref backend_pref = EncoderBackendPref::AUTO;
    RateControlMode rc_mode = RateControlMode::CBR;
    bool intra_refresh = false;
    StreamPreset preset = StreamPreset::CUSTOM;
};

struct EncodedPacket {
    std::vector<uint8_t> data; // Annex-B / AV1 OBU bitstream with inline parameter headers on IDR
    bool is_keyframe = false;
    VideoCodec codec = VideoCodec::H264;
    uint64_t capture_ts_us = 0;
    ChromaFormat chroma = ChromaFormat::YUV420;
    ColorDepth color_depth = ColorDepth::BIT8_SDR;
    bool intra_refresh = false;
};

struct DecodedFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    bool is_nv12 = true; // true = NV12/P010 (2 planes: Y, UV), false = YUV420P/YUV444P (3 planes: Y, U, V)
    std::vector<uint8_t> y;
    std::vector<uint8_t> u; // Also holds interleaved UV when is_nv12 == true
    std::vector<uint8_t> v;
    uint32_t y_stride = 0;
    uint32_t u_stride = 0;
    uint32_t v_stride = 0;
    ChromaFormat chroma = ChromaFormat::YUV420;
    ColorDepth color_depth = ColorDepth::BIT8_SDR;
    bool is_hw_vulkan = false;
};

struct CursorImage {
    uint32_t serial = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t hot_x = 0;
    uint16_t hot_y = 0;
    bool visible = true;
    std::vector<uint8_t> rgba; // 4 * width * height bytes
};

class IScreenCapture {
public:
    virtual ~IScreenCapture() = default;
    virtual std::vector<RemoteDisplayInfo> list_displays() = 0;
    virtual bool select_display(uint16_t index) = 0;
    virtual bool capture_frame(CapturedFrame& out_frame) = 0;
    virtual bool query_cursor(CursorImage& out_cursor, uint32_t& last_serial) = 0;
    virtual void set_privacy_mode(bool enabled) = 0;
    virtual bool set_resolution(uint16_t width, uint16_t height) {
        (void)width;
        (void)height;
        return false;
    }
    virtual void restore_resolution() {}
    virtual bool ensure_virtual_display(uint16_t width,
                                        uint16_t height,
                                        uint16_t refresh_hz,
                                        bool solo_mode,
                                        RemoteDisplayInfo* out_info = nullptr) {
        (void)width;
        (void)height;
        (void)refresh_hz;
        (void)solo_mode;
        (void)out_info;
        return false;
    }
    virtual void destroy_virtual_display() {}
    virtual bool has_virtual_display() const { return false; }
    virtual std::string virtual_display_backend_name() const { return "none"; }
    virtual void end_session() {}
    // When enabled and a DMA-BUF frame is captured uncropped, capture backends may skip CPU mmap/conversion.
    virtual void set_zero_copy_consumer(bool enabled) { (void)enabled; }
};

class IVideoEncoder {
public:
    virtual ~IVideoEncoder() = default;
    virtual bool init(uint32_t width, uint32_t height, uint32_t fps,
                      uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw = true) = 0;
    virtual bool init(const VideoEncodeConfig& cfg) {
        return init(cfg.width, cfg.height, cfg.fps, cfg.bitrate_kbps, cfg.codec, cfg.prefer_hw);
    }
    virtual bool encode(const CapturedFrame& frame, EncodedPacket& out_pkt) = 0;
    virtual void force_keyframe() = 0;
    virtual bool set_bitrate(uint32_t bitrate_kbps) {
        (void)bitrate_kbps;
        return false;
    }
    virtual bool is_zero_copy() const { return false; }
    virtual std::string name() const = 0;
    virtual VideoCodec codec() const = 0;
};

class IVideoDecoder {
public:
    virtual ~IVideoDecoder() = default;
    virtual bool init(VideoCodec codec) = 0;
    virtual bool init(VideoCodec codec, DecoderBackendPref pref) {
        (void)pref;
        return init(codec);
    }
    virtual bool decode(const uint8_t* data, size_t len, DecodedFrame& out_frame) = 0;
    virtual std::string name() const = 0;
};

class IInputInjector {
public:
    virtual ~IInputInjector() = default;
    virtual void begin_session() {}
    virtual void set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) = 0;
    virtual void inject_mouse_move(float x, float y, bool relative) = 0;
    virtual void inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) = 0;
    virtual void inject_mouse_wheel(float dx, float dy) = 0;
    virtual void inject_key(uint16_t hid_code, bool down, uint16_t modifiers) = 0;
    virtual void release_all() = 0;
};

class IAudioCapture {
public:
    virtual ~IAudioCapture() = default;
    virtual bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) = 0;
    virtual bool read_frames(int16_t* pcm_out, size_t frame_count) = 0;
    virtual void set_host_speakers_muted(bool muted) { (void)muted; }
    virtual void close() = 0;
};

class IMicCapture {
public:
    virtual ~IMicCapture() = default;
    virtual bool init(uint32_t sample_rate = 48000, uint8_t channels = 1) = 0;
    virtual bool read_frames(int16_t* pcm_out, size_t frame_count) = 0;
    virtual void close() = 0;
};

class IMicSink {
public:
    virtual ~IMicSink() = default;
    virtual bool init(uint32_t sample_rate = 48000, uint8_t channels = 1) = 0;
    virtual bool write_frames(const int16_t* pcm_in, size_t frame_count) = 0;
    virtual void close() = 0;
};

class IAudioPlayback {
public:
    virtual ~IAudioPlayback() = default;
    virtual bool init(uint32_t sample_rate = 48000, uint8_t channels = 2) = 0;
    virtual bool write_frames(const int16_t* pcm_in, size_t frame_count) = 0;
    virtual void close() = 0;
};

class IAudioPacketEncoder {
public:
    virtual ~IAudioPacketEncoder() = default;
    virtual AudioCodec codec() const = 0;
    virtual bool init(uint32_t sample_rate, uint8_t channels, uint32_t bitrate_kbps, bool voice_mode = false) = 0;
    virtual bool set_bitrate(uint32_t bitrate_kbps) = 0;
    virtual bool encode(const int16_t* pcm_in, size_t frame_count, std::vector<uint8_t>& out_packet) = 0;
    virtual void close() = 0;
};

class IAudioPacketDecoder {
public:
    virtual ~IAudioPacketDecoder() = default;
    virtual AudioCodec codec() const = 0;
    virtual bool init(uint32_t sample_rate, uint8_t channels) = 0;
    virtual bool decode(const uint8_t* data, size_t len, size_t frame_count, std::vector<int16_t>& out_pcm) = 0;
    virtual bool decode_plc(size_t frame_count, std::vector<int16_t>& out_pcm) = 0;
    virtual void close() = 0;
};

class IClipboard {
public:
    virtual ~IClipboard() = default;
    virtual void start(std::function<void(const std::string&)> on_local_change) = 0;
    virtual void stop() = 0;
    virtual void set_text(const std::string& text) = 0;
};

class IGamepadHost {
public:
    virtual ~IGamepadHost() = default;
    virtual void set_feedback_callback(std::function<void(const GamepadFeedback&)> cb) = 0;
    virtual void set_raw_hid_out_callback(std::function<void(uint8_t slot, const uint8_t* report, size_t len)> cb) = 0;
    virtual void set_haptic_audio_callback(std::function<void(uint8_t slot, const int16_t* pcm_4ch, size_t frames)> cb) = 0;
    virtual void on_gamepad_connect(const GamepadInfo& info) = 0;
    virtual void on_gamepad_disconnect(uint8_t slot) = 0;
    virtual void on_gamepad_state(const GamepadState& state) = 0;
    virtual void on_gamepad_raw_hid_in(uint8_t slot, const uint8_t* report, size_t len) = 0;
    virtual void release_all() = 0;
};

} // namespace novadesk
