#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace novadesk {

inline constexpr uint16_t kDiscoveryPort = 47988;
inline constexpr uint16_t kControlPort = 47989;
inline constexpr uint16_t kMediaPort = 47990;

inline constexpr uint32_t kMagic = 0x5344564E; // "NVDS" little-endian
inline constexpr uint8_t kProtocolVersion = 1;
inline constexpr size_t kMaxTcpPayload = 4 * 1024 * 1024;
inline constexpr size_t kUdpFragPayload = 1280;
inline constexpr size_t kMaxUdpPacket = 1500;

enum class VideoCodec : uint8_t {
    H264 = 1,
    HEVC = 2,
    AV1 = 3,
};

enum class AudioCodec : uint8_t {
    NONE = 0,
    PCM16 = 1,
    IMA_ADPCM = 2,
    OPUS = 3,
};

enum class ChromaFormat : uint8_t {
    YUV420 = 0,
    YUV444 = 1,
};

enum class ColorDepth : uint8_t {
    BIT8_SDR = 0,
    BIT10_HDR = 1,
};

enum class EncoderBackendPref : uint8_t {
    AUTO = 0,
    VULKAN = 1,
    NVENC = 2,
    VAAPI = 3,
    SOFTWARE = 4,
};

enum class DecoderBackendPref : uint8_t {
    AUTO = 0,
    VULKAN = 1,
    VAAPI = 2,
    NVDEC = 3,
    SOFTWARE = 4,
};

enum class RateControlMode : uint8_t {
    CBR = 0,
    VBR = 1,
    CQP = 2,
};

enum class FecMode : uint8_t {
    OFF = 0,
    AUTO = 1,
    STRONG = 2,
};

enum class StreamPreset : uint8_t {
    CUSTOM = 0,
    DESKTOP_444 = 1,
    GAMING_ULL = 2,
    CINEMA_4K_HDR = 3,
    WAN_SAVER = 4,
};

inline constexpr uint16_t kCapsMagic = 0x4332u; // "C2" optional v2 capability trailer

enum SessionCaps : uint32_t {
    kCapHevc           = 1u << 0,
    kCapAv1            = 1u << 1,
    kCapChroma444      = 1u << 2,
    kCapHdr10          = 1u << 3,
    kCapOpus           = 1u << 4,
    kCapFec            = 1u << 5,
    kCapVulkanZeroCopy = 1u << 6,
    kCapMicPassthrough = 1u << 7,
};

enum ClientPermissions : uint32_t {
    kPermInput = 1u << 0,
    kPermClipboard = 1u << 1,
    kPermFiles = 1u << 2,
    kPermAudio = 1u << 3,
    kPermMic = 1u << 4,
    kPermGamepad = 1u << 5,
    kPermAll = 0x3Fu,
    kPermGuestGamepadOnly = kPermAudio | kPermGamepad,
};

enum class TcpMsgType : uint8_t {
    // Handshake (unencrypted)
    HELLO = 0x01,
    HELLO_ACK = 0x02,
    AUTH = 0x03,
    AUTH_OK = 0x04,
    AUTH_FAIL = 0x05,

    // Stream control (encrypted)
    STREAM_CONFIG = 0x10,
    REQUEST_IDR = 0x11,
    PING = 0x12,
    PONG = 0x13,
    PRIVACY_MODE = 0x14,
    DISPLAY_LIST = 0x15,
    PAIR_GRANT = 0x16,
    CLIENT_PERMISSIONS = 0x17,
    DIAGNOSTICS_REQ = 0x18,
    DIAGNOSTICS_RESP = 0x19,
    DISCONNECT = 0x1F,

    // Reliable input (encrypted)
    INPUT_KEY = 0x20,
    INPUT_MOUSE_BUTTON = 0x21,
    INPUT_MOUSE_WHEEL = 0x22,
    GAMEPAD_CONNECT = 0x24,
    GAMEPAD_DISCONNECT = 0x25,
    GAMEPAD_FEEDBACK = 0x26,

    // Cursor & Clipboard (encrypted)
    CURSOR_SHAPE = 0x30,
    CLIPBOARD_TEXT = 0x31,

    // File transfer (encrypted)
    FILE_OFFER = 0x40,
    FILE_CHUNK = 0x41,
    FILE_DONE = 0x42,
    FILE_ACK = 0x43,

    // Remote File Manager (encrypted)
    FS_LIST_REQ = 0x44,
    FS_LIST_RESP = 0x45,
    FS_MKDIR_REQ = 0x46,
    FS_DELETE_REQ = 0x47,
    FS_OP_RESP = 0x48,
    FS_DOWNLOAD_REQ = 0x49,

    // Encrypted USB/IP Tunnel (encrypted)
    USBIP_TUNNEL_OPEN = 0x50,
    USBIP_TUNNEL_DATA = 0x51,
    USBIP_TUNNEL_CLOSE = 0x52,
};

enum class UdpMsgType : uint8_t {
    UDP_BIND = 0x01,
    UDP_VIDEO_FRAG = 0x02,
    UDP_VIDEO_NACK = 0x03,
    UDP_PLI = 0x04,
    UDP_AUDIO = 0x05,
    UDP_MOUSE_MOVE = 0x06,
    UDP_GAMEPAD_STATE = 0x07,
    UDP_GAMEPAD_HID_OUT = 0x08,
    UDP_HAPTIC_AUDIO = 0x09,
    UDP_VIDEO_FEC = 0x0A,
    UDP_MIC_AUDIO = 0x0B,
};

// TCP frame header (8 bytes):
// [0..3] length (uint32_t LE): bytes following this 8-byte header
// [4]    type   (TcpMsgType)
// [5]    flags  (bit0 = encrypted)
// [6..7] reserved
inline constexpr uint8_t kTcpFlagEncrypted = 0x01;
inline constexpr size_t kTcpHeaderSize = 8;

// UDP header (16 bytes, unencrypted AAD + nonce source):
// [0..3]  magic      (uint32_t LE = kMagic)
// [4..7]  session_id (uint32_t LE)
// [8..15] packet_seq (uint64_t LE)
inline constexpr size_t kUdpHeaderSize = 16;

// Video fragment flags
inline constexpr uint8_t kVideoFlagKeyframe = 0x01;
inline constexpr uint8_t kVideoFlagHevc = 0x02;
inline constexpr uint8_t kVideoFlagAv1 = 0x04;
inline constexpr uint8_t kVideoFlagHdr10 = 0x08;
inline constexpr uint8_t kVideoFlag444 = 0x10;
inline constexpr uint8_t kVideoFlagIntraRefresh = 0x20;

inline VideoCodec video_codec_from_flags(uint8_t flags) {
    if ((flags & kVideoFlagAv1) != 0) return VideoCodec::AV1;
    if ((flags & kVideoFlagHevc) != 0) return VideoCodec::HEVC;
    return VideoCodec::H264;
}

inline uint8_t video_flags_from_codec(VideoCodec codec) {
    switch (codec) {
        case VideoCodec::AV1: return kVideoFlagAv1;
        case VideoCodec::HEVC: return kVideoFlagHevc;
        case VideoCodec::H264:
        default: return 0;
    }
}

// Mouse move flags
inline constexpr uint8_t kMouseFlagRelative = 0x01;

// Key modifiers (matches HID / SDL bitmask convention)
enum KeyMod : uint16_t {
    MOD_NONE = 0,
    MOD_LSHIFT = 1 << 0,
    MOD_RSHIFT = 1 << 1,
    MOD_LCTRL = 1 << 2,
    MOD_RCTRL = 1 << 3,
    MOD_LALT = 1 << 4,
    MOD_RALT = 1 << 5,
    MOD_LGUI = 1 << 6,
    MOD_RGUI = 1 << 7,
    MOD_CAPS = 1 << 8,
};

inline constexpr uint16_t kMinStreamWidth = 640;
inline constexpr uint16_t kMinStreamHeight = 480;
inline constexpr uint16_t kMaxStreamWidth = 4096;
inline constexpr uint16_t kMaxStreamHeight = 2160;

inline void sanitize_stream_resolution(uint16_t& w, uint16_t& h) {
    if (w == 0 || h == 0) {
        w = 0;
        h = 0;
        return;
    }
    w = static_cast<uint16_t>(std::clamp<int>(w, kMinStreamWidth, kMaxStreamWidth) & ~1);
    h = static_cast<uint16_t>(std::clamp<int>(h, kMinStreamHeight, kMaxStreamHeight) & ~1);
}

struct CvtModeline {
    uint16_t hdisplay = 0;
    uint16_t hsync_start = 0;
    uint16_t hsync_end = 0;
    uint16_t htotal = 0;
    uint16_t vdisplay = 0;
    uint16_t vsync_start = 0;
    uint16_t vsync_end = 0;
    uint16_t vtotal = 0;
    double pclk_mhz = 0.0;
};

// VESA CVT 1.2 Reduced Blanking v2 (exact even-pixel granularity — no 8px rounding).
inline CvtModeline compute_cvt_rb2_modeline(uint16_t width, uint16_t height, uint16_t refresh_hz) {
    sanitize_stream_resolution(width, height);
    if (width == 0 || height == 0) {
        width = 1920;
        height = 1080;
    }
    uint16_t hz = (refresh_hz < 30) ? 30 : ((refresh_hz > 120) ? 120 : refresh_hz);

    constexpr uint16_t kHFrontPorch = 8;
    constexpr uint16_t kHSync = 32;
    constexpr uint16_t kHBlank = 80;
    constexpr uint16_t kVSync = 8;
    constexpr uint16_t kVBackPorch = 6;
    constexpr double kMinVbiSec = 0.000460;

    double h_period_est = ((1.0 / static_cast<double>(hz)) - kMinVbiSec) / static_cast<double>(height);
    if (h_period_est <= 1e-9) h_period_est = 1e-5;
    uint32_t vbi_lines = static_cast<uint32_t>(kMinVbiSec / h_period_est) + 1u;
    if (vbi_lines < static_cast<uint32_t>(kVSync + kVBackPorch + 3u)) {
        vbi_lines = static_cast<uint32_t>(kVSync + kVBackPorch + 3u);
    }
    uint16_t v_front_porch = static_cast<uint16_t>(vbi_lines - kVSync - kVBackPorch);

    CvtModeline m{};
    m.hdisplay = width;
    m.hsync_start = static_cast<uint16_t>(width + kHFrontPorch);
    m.hsync_end = static_cast<uint16_t>(width + kHFrontPorch + kHSync);
    m.htotal = static_cast<uint16_t>(width + kHBlank);
    m.vdisplay = height;
    m.vsync_start = static_cast<uint16_t>(height + v_front_porch);
    m.vsync_end = static_cast<uint16_t>(m.vsync_start + kVSync);
    m.vtotal = static_cast<uint16_t>(height + vbi_lines);
    double raw_mhz = (static_cast<double>(m.htotal) * static_cast<double>(m.vtotal) * static_cast<double>(hz)) / 1000000.0;
    m.pclk_mhz = static_cast<double>(static_cast<uint64_t>(raw_mhz * 1000.0 + 0.5)) / 1000.0;
    return m;
}

struct StreamConfig {
    uint16_t display_index = 0;
    uint16_t target_fps = 60;
    uint32_t bitrate_kbps = 15000;
    VideoCodec video_codec = VideoCodec::H264;
    AudioCodec audio_codec = AudioCodec::IMA_ADPCM;
    uint8_t audio_enabled = 1;
    uint8_t low_latency_mode = 1;
    uint16_t desired_width = 0;  // 0 = keep host native resolution
    uint16_t desired_height = 0;
    uint8_t virtual_display_mode = 2; // 0 = physical/legacy, 1 = virtual extend, 2 = virtual solo
    // v2.0 extensions (backward-compatible defaults)
    ChromaFormat chroma = ChromaFormat::YUV420;
    ColorDepth color_depth = ColorDepth::BIT8_SDR;
    EncoderBackendPref encoder_pref = EncoderBackendPref::AUTO;
    RateControlMode rc_mode = RateControlMode::CBR;
    uint8_t intra_refresh = 0;
    uint8_t abr_enabled = 1;
    FecMode fec_mode = FecMode::AUTO;
    uint8_t mic_enabled = 0;
    uint8_t mute_host_audio = 0;
    uint16_t audio_bitrate_kbps = 128;
    StreamPreset preset = StreamPreset::CUSTOM;
};

inline void apply_stream_preset(StreamConfig& cfg, StreamPreset preset) {
    cfg.preset = preset;
    switch (preset) {
        case StreamPreset::DESKTOP_444:
            cfg.target_fps = 60;
            cfg.bitrate_kbps = 25000;
            cfg.video_codec = VideoCodec::H264;
            cfg.chroma = ChromaFormat::YUV444;
            cfg.color_depth = ColorDepth::BIT8_SDR;
            cfg.rc_mode = RateControlMode::VBR;
            cfg.low_latency_mode = 1;
            cfg.fec_mode = FecMode::AUTO;
            break;
        case StreamPreset::GAMING_ULL:
            cfg.target_fps = 120;
            cfg.bitrate_kbps = 35000;
            cfg.chroma = ChromaFormat::YUV420;
            cfg.color_depth = ColorDepth::BIT8_SDR;
            cfg.rc_mode = RateControlMode::CBR;
            cfg.intra_refresh = 1;
            cfg.low_latency_mode = 1;
            cfg.fec_mode = FecMode::AUTO;
            break;
        case StreamPreset::CINEMA_4K_HDR:
            cfg.target_fps = 60;
            cfg.bitrate_kbps = 60000;
            cfg.video_codec = VideoCodec::HEVC;
            cfg.chroma = ChromaFormat::YUV420;
            cfg.color_depth = ColorDepth::BIT10_HDR;
            cfg.rc_mode = RateControlMode::VBR;
            cfg.low_latency_mode = 1;
            cfg.fec_mode = FecMode::AUTO;
            break;
        case StreamPreset::WAN_SAVER:
            cfg.target_fps = 60;
            cfg.bitrate_kbps = 10000;
            cfg.video_codec = VideoCodec::HEVC;
            cfg.audio_codec = AudioCodec::OPUS;
            cfg.audio_bitrate_kbps = 96;
            cfg.chroma = ChromaFormat::YUV420;
            cfg.color_depth = ColorDepth::BIT8_SDR;
            cfg.rc_mode = RateControlMode::CBR;
            cfg.abr_enabled = 1;
            cfg.fec_mode = FecMode::STRONG;
            break;
        case StreamPreset::CUSTOM:
        default:
            break;
    }
}

struct FsEntry {
    std::string name;
    bool is_dir = false;
    uint64_t size = 0;
    uint64_t mtime = 0;
};

struct RemoteDisplayInfo {
    uint16_t index = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t refresh_hz = 60;
    uint8_t is_primary = 0;
    std::string name;
};

struct HostStats {
    uint64_t frames_captured = 0;
    uint64_t frames_encoded = 0;
    uint64_t packets_sent = 0;
    uint64_t packet_retransmits = 0;
    uint32_t current_fps = 0;
    uint32_t encode_us = 0;
    uint32_t capture_us = 0;
    uint32_t bitrate_kbps = 0;
    uint32_t rtt_us = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    bool client_connected = false;
    std::string client_addr;
    std::string encoder_name;
    // v2.0 telemetry
    uint32_t jitter_us = 0;
    uint32_t packet_loss_permille = 0;
    uint64_t fec_recovered = 0;
    uint32_t abr_target_kbps = 0;
    ChromaFormat active_chroma = ChromaFormat::YUV420;
    ColorDepth active_color_depth = ColorDepth::BIT8_SDR;
    bool zero_copy_active = false;
    std::string active_audio_codec = "ima-adpcm";
};

// Endian-safe binary writer (little-endian)
class ByteWriter {
public:
    explicit ByteWriter(size_t reserve_bytes = 256) { buf_.reserve(reserve_bytes); }

    void write_u8(uint8_t v) { buf_.push_back(v); }

    void write_u16(uint16_t v) {
        buf_.push_back(static_cast<uint8_t>(v & 0xFF));
        buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }

    void write_i16(int16_t v) {
        write_u16(static_cast<uint16_t>(v));
    }

    void write_u32(uint32_t v) {
        buf_.push_back(static_cast<uint8_t>(v & 0xFF));
        buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        buf_.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        buf_.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    }

    void write_i32(int32_t v) {
        write_u32(static_cast<uint32_t>(v));
    }

    void write_u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            buf_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }

    void write_f32(float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        write_u32(bits);
    }

    void write_bytes(const void* data, size_t len) {
        if (len == 0) return;
        const auto* p = static_cast<const uint8_t*>(data);
        buf_.insert(buf_.end(), p, p + len);
    }

    void write_str16(const std::string& s) {
        uint16_t len = static_cast<uint16_t>(std::min<size_t>(s.size(), 65535));
        write_u16(len);
        write_bytes(s.data(), len);
    }

    void write_str32(const std::string& s) {
        uint32_t len = static_cast<uint32_t>(s.size());
        write_u32(len);
        write_bytes(s.data(), len);
    }

    std::vector<uint8_t>& data() { return buf_; }
    const std::vector<uint8_t>& data() const { return buf_; }

private:
    std::vector<uint8_t> buf_;
};

// Endian-safe binary reader (little-endian)
class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t len) : data_(data), len_(len), pos_(0) {}
    explicit ByteReader(const std::vector<uint8_t>& v)
        : data_(v.data()), len_(v.size()), pos_(0) {}

    size_t remaining() const { return len_ - pos_; }
    size_t offset() const { return pos_; }
    bool ok() const { return !error_; }

    uint8_t read_u8() {
        if (remaining() < 1) {
            error_ = true;
            return 0;
        }
        return data_[pos_++];
    }

    uint16_t read_u16() {
        if (remaining() < 2) {
            error_ = true;
            return 0;
        }
        uint16_t v = static_cast<uint16_t>(data_[pos_]) |
                     (static_cast<uint16_t>(data_[pos_ + 1]) << 8);
        pos_ += 2;
        return v;
    }

    int16_t read_i16() {
        return static_cast<int16_t>(read_u16());
    }

    uint32_t read_u32() {
        if (remaining() < 4) {
            error_ = true;
            return 0;
        }
        uint32_t v = static_cast<uint32_t>(data_[pos_]) |
                     (static_cast<uint32_t>(data_[pos_ + 1]) << 8) |
                     (static_cast<uint32_t>(data_[pos_ + 2]) << 16) |
                     (static_cast<uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return v;
    }

    int32_t read_i32() {
        return static_cast<int32_t>(read_u32());
    }

    uint64_t read_u64() {
        if (remaining() < 8) {
            error_ = true;
            return 0;
        }
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) {
            v |= static_cast<uint64_t>(data_[pos_ + i]) << (8 * i);
        }
        pos_ += 8;
        return v;
    }

    float read_f32() {
        uint32_t bits = read_u32();
        float v = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }

    bool read_bytes(void* out, size_t len) {
        if (remaining() < len) {
            error_ = true;
            return false;
        }
        if (len > 0) {
            std::memcpy(out, data_ + pos_, len);
            pos_ += len;
        }
        return true;
    }

    std::string read_str16() {
        uint16_t len = read_u16();
        if (error_ || remaining() < len) {
            error_ = true;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return s;
    }

    std::string read_str32(uint32_t max_len = 2 * 1024 * 1024) {
        uint32_t len = read_u32();
        if (error_ || len > max_len || remaining() < len) {
            error_ = true;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return s;
    }

    const uint8_t* ptr() const { return data_ + pos_; }

private:
    const uint8_t* data_;
    size_t len_;
    size_t pos_;
    bool error_ = false;
};

inline constexpr uint16_t kStreamConfigV2Magic = 0x5632; // "V2"
inline constexpr size_t kStreamConfigV2ExtBytes = 14;

inline void write_stream_config_v2_ext(ByteWriter& w, const StreamConfig& cfg) {
    w.write_u16(kStreamConfigV2Magic);
    w.write_u8(static_cast<uint8_t>(cfg.chroma));
    w.write_u8(static_cast<uint8_t>(cfg.color_depth));
    w.write_u8(static_cast<uint8_t>(cfg.encoder_pref));
    w.write_u8(static_cast<uint8_t>(cfg.rc_mode));
    w.write_u8(cfg.intra_refresh);
    w.write_u8(cfg.abr_enabled);
    w.write_u8(static_cast<uint8_t>(cfg.fec_mode));
    w.write_u8(cfg.mic_enabled);
    w.write_u8(cfg.mute_host_audio);
    w.write_u16(cfg.audio_bitrate_kbps);
    w.write_u8(static_cast<uint8_t>(cfg.preset));
}

inline bool read_stream_config_v2_ext(ByteReader& r, StreamConfig& cfg) {
    if (r.remaining() < kStreamConfigV2ExtBytes) return false;
    uint16_t magic = r.read_u16();
    if (!r.ok() || magic != kStreamConfigV2Magic) return false;
    uint8_t ch = r.read_u8();
    uint8_t cd = r.read_u8();
    uint8_t ep = r.read_u8();
    uint8_t rc = r.read_u8();
    cfg.chroma = (ch == static_cast<uint8_t>(ChromaFormat::YUV444)) ? ChromaFormat::YUV444 : ChromaFormat::YUV420;
    cfg.color_depth = (cd == static_cast<uint8_t>(ColorDepth::BIT10_HDR)) ? ColorDepth::BIT10_HDR : ColorDepth::BIT8_SDR;
    cfg.encoder_pref = (ep <= static_cast<uint8_t>(EncoderBackendPref::SOFTWARE))
                           ? static_cast<EncoderBackendPref>(ep) : EncoderBackendPref::AUTO;
    cfg.rc_mode = (rc <= static_cast<uint8_t>(RateControlMode::CQP))
                      ? static_cast<RateControlMode>(rc) : RateControlMode::CBR;
    cfg.intra_refresh = r.read_u8() ? 1 : 0;
    cfg.abr_enabled = r.read_u8() ? 1 : 0;
    uint8_t fm = r.read_u8();
    cfg.fec_mode = (fm <= static_cast<uint8_t>(FecMode::STRONG))
                       ? static_cast<FecMode>(fm) : FecMode::AUTO;
    cfg.mic_enabled = r.read_u8() ? 1 : 0;
    cfg.mute_host_audio = r.read_u8() ? 1 : 0;
    uint16_t ab = r.read_u16();
    cfg.audio_bitrate_kbps = std::clamp<uint16_t>(ab, 24, 510);
    uint8_t pr = r.read_u8();
    cfg.preset = (pr <= static_cast<uint8_t>(StreamPreset::WAN_SAVER))
                     ? static_cast<StreamPreset>(pr) : StreamPreset::CUSTOM;
    return r.ok();
}

} // namespace novadesk
