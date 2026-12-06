#include "win_usbip_dualsense.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <utility>

namespace novadesk {

namespace {

inline constexpr uint16_t kUsbIpVersion = 0x0111u;
inline constexpr uint16_t kOpReqDevlist = 0x8005u;
inline constexpr uint16_t kOpRepDevlist = 0x0005u;
inline constexpr uint16_t kOpReqImport = 0x8003u;
inline constexpr uint16_t kOpRepImport = 0x0003u;

inline constexpr uint32_t kUsbIpCmdSubmit = 1u;
inline constexpr uint32_t kUsbIpCmdUnlink = 2u;
inline constexpr uint32_t kUsbIpRetSubmit = 3u;
inline constexpr uint32_t kUsbIpRetUnlink = 4u;

inline constexpr uint32_t kUsbIpDirOut = 0u;
inline constexpr uint32_t kUsbIpDirIn = 1u;
inline constexpr uint32_t kUsbIpSpeedFull = 2u;

inline constexpr int32_t kErrInval = -22;
inline constexpr int32_t kErrPipe = -32;
inline constexpr int32_t kErrConnReset = -104;

inline constexpr size_t kUsbIpHeaderSize = 48;
inline constexpr size_t kUsbIpIsoDescSize = 16;
inline constexpr size_t kUsbIpDeviceRecordSize = 312;
inline constexpr size_t kHapticChunkFrames = 480;
inline constexpr size_t kMaxPendingQueue = 64;
inline constexpr size_t kMaxInputQueue = 16;

inline void put_be16(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[1] = static_cast<uint8_t>(v & 0xFFu);
}

inline void put_be32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline void put_be32s(uint8_t* dst, int32_t v) {
    put_be32(dst, static_cast<uint32_t>(v));
}

inline uint16_t get_be16(const uint8_t* src) {
    return (static_cast<uint16_t>(src[0]) << 8) |
           static_cast<uint16_t>(src[1]);
}

inline uint32_t get_be32(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8) |
           static_cast<uint32_t>(src[3]);
}

inline int32_t get_be32s(const uint8_t* src) {
    return static_cast<int32_t>(get_be32(src));
}

bool validate_dualsense_calib_05(const uint8_t* data, size_t len) {
    if (!data || len < 35 || data[0] != 0x05) return false;
    int32_t speed_2x = static_cast<int32_t>(detail::get_le16s(data + 19)) +
                       static_cast<int32_t>(detail::get_le16s(data + 21));
    if (speed_2x <= 0) return false;
    for (int axis = 0; axis < 3; ++axis) {
        int32_t bias = detail::get_le16s(data + 1 + axis * 2);
        int32_t plus = detail::get_le16s(data + 7 + axis * 4);
        int32_t minus = detail::get_le16s(data + 9 + axis * 4);
        int32_t denom = (plus - bias) + (bias - minus);
        if (denom <= 0) return false;
    }
    for (int axis = 0; axis < 3; ++axis) {
        int32_t plus = detail::get_le16s(data + 23 + axis * 4);
        int32_t minus = detail::get_le16s(data + 25 + axis * 4);
        if (plus - minus <= 0) return false;
    }
    return true;
}

bool has_nonzero_bytes(const uint8_t* p, size_t n) {
    if (!p) return false;
    for (size_t i = 0; i < n; ++i) {
        if (p[i] != 0) return true;
    }
    return false;
}

size_t dualsense_feature_default_size(uint8_t rnum) {
    switch (rnum) {
        case 0x05: return 41;
        case 0x08: return 48;
        case 0x09: return 20;
        case 0x0A: return 27;
        case 0x20: return 64;
        case 0x21: return 5;
        case 0x22: return 64;
        case 0x80: return 64;
        case 0x81: return 64;
        case 0x82: return 10;
        case 0x83: return 64;
        case 0x84: return 64;
        case 0x85: return 3;
        case 0xA0: return 2;
        case 0xE0: return 64;
        case 0xF0: return 64;
        case 0xF1: return 64;
        case 0xF2: return 16;
        case 0xF4: return 64;
        case 0xF5: return 4;
        default: return 0;
    }
}

void build_device_record(const std::string& busid, uint8_t out[kUsbIpDeviceRecordSize]) {
    std::memset(out, 0, kUsbIpDeviceRecordSize);
    std::string path = "/sys/devices/platform/novadesk/usb1/" + busid;
    std::memcpy(out, path.data(), std::min<size_t>(path.size(), 255));
    std::memcpy(out + 256, busid.data(), std::min<size_t>(busid.size(), 31));
    put_be32(out + 288, 1u);                // busnum
    put_be32(out + 292, 1u);                // devnum
    put_be32(out + 296, kUsbIpSpeedFull);   // speed = USBIP_SPEED_FULL (2)
    put_be16(out + 300, kSonyVendorId);     // idVendor = 0x054C
    put_be16(out + 302, kDualSenseProductId); // idProduct = 0x0CE6
    put_be16(out + 304, 0x0100u);           // bcdDevice = 0x0100
    out[306] = 0x00;                        // bDeviceClass
    out[307] = 0x00;                        // bDeviceSubClass
    out[308] = 0x00;                        // bDeviceProtocol
    out[309] = 1;                           // bConfigurationValue
    out[310] = 1;                           // bNumConfigurations
    out[311] = 4;                           // bNumInterfaces
}

std::vector<uint8_t> build_usb_device_descriptor() {
    return {
        18,         // bLength
        0x01,       // bDescriptorType = DEVICE
        0x00, 0x02, // bcdUSB = 2.00
        0x00,       // bDeviceClass
        0x00,       // bDeviceSubClass
        0x00,       // bDeviceProtocol
        64,         // bMaxPacketSize0
        0x4C, 0x05, // idVendor = 0x054C
        0xE6, 0x0C, // idProduct = 0x0CE6
        0x00, 0x01, // bcdDevice = 0x0100
        1,          // iManufacturer
        2,          // iProduct
        3,          // iSerialNumber
        1           // bNumConfigurations
    };
}

std::vector<uint8_t> build_hid_descriptor() {
    const uint16_t rpt_len = static_cast<uint16_t>(sizeof(kDualSenseUsbHidReportDesc));
    return {
        9,          // bLength
        0x21,       // bDescriptorType = HID
        0x11, 0x01, // bcdHID = 1.11
        0x00,       // bCountryCode
        1,          // bNumDescriptors
        0x22,       // bDescriptorType = REPORT
        static_cast<uint8_t>(rpt_len & 0xFFu),
        static_cast<uint8_t>((rpt_len >> 8) & 0xFFu)
    };
}

std::vector<uint8_t> build_usb_config_descriptor() {
    std::vector<uint8_t> d;
    d.reserve(256);

    // Configuration Descriptor (9B) - wTotalLength patched at end
    d.insert(d.end(), {
        9,          // bLength
        0x02,       // bDescriptorType = CONFIGURATION
        0x00, 0x00, // wTotalLength (patched below)
        4,          // bNumInterfaces
        1,          // bConfigurationValue
        0,          // iConfiguration
        0xC0,       // bmAttributes (self-powered / remote-wakeup off)
        250         // bMaxPower (500 mA)
    });

    // =========================================================================
    // Interface 0: AudioControl (0x01 / 0x01 / 0x00)
    // =========================================================================
    d.insert(d.end(), {
        9, 0x04,    // bLength, INTERFACE
        0, 0, 0,    // bInterfaceNumber=0, bAlternateSetting=0, bNumEndpoints=0
        0x01, 0x01, 0x00, // Audio / AudioControl / proto 0
        0           // iInterface
    });

    // UAC1 Class-Specific AC Interface Header (10B) + Terminals (12+9+12+9 = 42B) => 52B
    d.insert(d.end(), {
        10, 0x24, 0x01, // CS_INTERFACE, HEADER
        0x00, 0x01,     // bcdADC = 1.00
        52, 0x00,       // wTotalLength = 52
        2,              // bInCollection = 2
        1, 2            // baInterfaceNr = {1, 2}
    });

    // Input Terminal ID=1: USB Streaming Out (0x0101), 4ch, wChannelConfig=0x0033 (FL/FR/RL/RR)
    d.insert(d.end(), {
        12, 0x24, 0x02, // CS_INTERFACE, INPUT_TERMINAL
        1,              // bTerminalID = 1
        0x01, 0x01,     // wTerminalType = 0x0101 (USB Streaming)
        0,              // bAssocTerminal
        4,              // bNrChannels = 4
        0x33, 0x00,     // wChannelConfig = 0x0033
        0, 0            // iChannelNames, iTerminal
    });

    // Output Terminal ID=2: Speaker (0x0301), bSourceID=1
    d.insert(d.end(), {
        9, 0x24, 0x03,  // CS_INTERFACE, OUTPUT_TERMINAL
        2,              // bTerminalID = 2
        0x01, 0x03,     // wTerminalType = 0x0301 (Speaker)
        0,              // bAssocTerminal
        1,              // bSourceID = 1
        0               // iTerminal
    });

    // Input Terminal ID=3: Microphone (0x0201), 1ch
    d.insert(d.end(), {
        12, 0x24, 0x02, // CS_INTERFACE, INPUT_TERMINAL
        3,              // bTerminalID = 3
        0x01, 0x02,     // wTerminalType = 0x0201 (Microphone)
        0,              // bAssocTerminal
        1,              // bNrChannels = 1
        0x01, 0x00,     // wChannelConfig = 0x0001 (Left Front / Mono)
        0, 0            // iChannelNames, iTerminal
    });

    // Output Terminal ID=4: USB Streaming In (0x0101), bSourceID=3
    d.insert(d.end(), {
        9, 0x24, 0x03,  // CS_INTERFACE, OUTPUT_TERMINAL
        4,              // bTerminalID = 4
        0x01, 0x01,     // wTerminalType = 0x0101 (USB Streaming)
        0,              // bAssocTerminal
        3,              // bSourceID = 3
        0               // iTerminal
    });

    // =========================================================================
    // Interface 1: AudioStreaming Out (0x01 / 0x02 / 0x00)
    // =========================================================================
    // Alt 0 (zero bandwidth, 0 endpoints)
    d.insert(d.end(), {
        9, 0x04,
        1, 0, 0,
        0x01, 0x02, 0x00,
        0
    });
    // Alt 1 (active, 1 endpoint: Isoch OUT ep=0x01)
    d.insert(d.end(), {
        9, 0x04,
        1, 1, 1,
        0x01, 0x02, 0x00,
        0
    });
    // CS_INTERFACE AS_GENERAL (7B)
    d.insert(d.end(), {
        7, 0x24, 0x01,
        1,              // bTerminalLink = 1
        1,              // bDelay = 1
        0x01, 0x00      // wFormatTag = PCM (0x0001)
    });
    // CS_INTERFACE FORMAT_TYPE_I (11B): 48000 Hz, 4 ch, 16-bit
    d.insert(d.end(), {
        11, 0x24, 0x02,
        0x01,           // FORMAT_TYPE_I
        4,              // bNrChannels = 4
        2,              // bSubframeSize = 2 bytes
        16,             // bBitResolution = 16 bits
        1,              // bSamFreqType = 1
        0x80, 0xBB, 0x00 // tSamFreq = 48000 Hz
    });
    // Standard Audio Endpoint Descriptor (9B): ep=0x01, Isoch, wMaxPacketSize=384, bInterval=1
    d.insert(d.end(), {
        9, 0x05,
        0x01,           // bEndpointAddress = OUT ep 1
        0x09,           // bmAttributes = Isochronous | Adaptive
        0x80, 0x01,     // wMaxPacketSize = 384 (48 * 4 * 2)
        1,              // bInterval = 1
        0, 0            // bRefresh, bSynchAddress
    });
    // CS_ENDPOINT EP_GENERAL (7B)
    d.insert(d.end(), {
        7, 0x25, 0x01,
        0x00, 0, 0x00, 0x00
    });

    // =========================================================================
    // Interface 2: AudioStreaming In (0x01 / 0x02 / 0x00)
    // =========================================================================
    // Alt 0 (zero bandwidth, 0 endpoints)
    d.insert(d.end(), {
        9, 0x04,
        2, 0, 0,
        0x01, 0x02, 0x00,
        0
    });
    // Alt 1 (active, 1 endpoint: Isoch IN ep=0x82)
    d.insert(d.end(), {
        9, 0x04,
        2, 1, 1,
        0x01, 0x02, 0x00,
        0
    });
    // CS_INTERFACE AS_GENERAL (7B)
    d.insert(d.end(), {
        7, 0x24, 0x01,
        4,              // bTerminalLink = 4
        1,              // bDelay = 1
        0x01, 0x00      // wFormatTag = PCM
    });
    // CS_INTERFACE FORMAT_TYPE_I (11B): 48000 Hz, 1 ch, 16-bit
    d.insert(d.end(), {
        11, 0x24, 0x02,
        0x01,           // FORMAT_TYPE_I
        1,              // bNrChannels = 1
        2,              // bSubframeSize = 2 bytes
        16,             // bBitResolution = 16 bits
        1,              // bSamFreqType = 1
        0x80, 0xBB, 0x00 // tSamFreq = 48000 Hz
    });
    // Standard Audio Endpoint Descriptor (9B): ep=0x82, Isoch IN, wMaxPacketSize=96, bInterval=1
    d.insert(d.end(), {
        9, 0x05,
        0x82,           // bEndpointAddress = IN ep 2
        0x05,           // bmAttributes = Isochronous | Async
        0x60, 0x00,     // wMaxPacketSize = 96 (48 * 1 * 2)
        1,              // bInterval = 1
        0, 0            // bRefresh, bSynchAddress
    });
    // CS_ENDPOINT EP_GENERAL (7B)
    d.insert(d.end(), {
        7, 0x25, 0x01,
        0x00, 0, 0x00, 0x00
    });

    // =========================================================================
    // Interface 3: HID DualSense (0x03 / 0x00 / 0x00)
    // =========================================================================
    d.insert(d.end(), {
        9, 0x04,
        3, 0, 2,
        0x03, 0x00, 0x00,
        0
    });
    auto hid_desc = build_hid_descriptor();
    d.insert(d.end(), hid_desc.begin(), hid_desc.end());

    // Interrupt IN ep=0x84 (wMaxPacketSize=64, bInterval=1)
    d.insert(d.end(), {
        7, 0x05,
        0x84,           // bEndpointAddress = IN ep 4
        0x03,           // bmAttributes = Interrupt
        0x40, 0x00,     // wMaxPacketSize = 64
        1               // bInterval = 1
    });
    // Interrupt OUT ep=0x03 (wMaxPacketSize=64, bInterval=1)
    d.insert(d.end(), {
        7, 0x05,
        0x03,           // bEndpointAddress = OUT ep 3
        0x03,           // bmAttributes = Interrupt
        0x40, 0x00,     // wMaxPacketSize = 64
        1               // bInterval = 1
    });

    detail::put_le16(d.data() + 2, static_cast<uint16_t>(d.size()));
    return d;
}

std::vector<uint8_t> build_utf16_string_descriptor(const char* ascii) {
    size_t slen = ascii ? std::strlen(ascii) : 0;
    size_t total = std::min<size_t>(2 + slen * 2, 254);
    std::vector<uint8_t> out(total, 0);
    out[0] = static_cast<uint8_t>(total);
    out[1] = 0x03; // STRING descriptor
    size_t chars = (total - 2) / 2;
    for (size_t i = 0; i < chars; ++i) {
        out[2 + i * 2] = static_cast<uint8_t>(ascii[i]);
        out[2 + i * 2 + 1] = 0x00;
    }
    return out;
}

std::vector<uint8_t> build_usb_string_descriptor(uint8_t index) {
    switch (index) {
        case 0:
            return {4, 0x03, 0x09, 0x04}; // English (US) 0x0409
        case 1:
            return build_utf16_string_descriptor("Sony Interactive Entertainment");
        case 2:
            return build_utf16_string_descriptor("DualSense Wireless Controller");
        case 3:
            return build_utf16_string_descriptor("RGDS0001");
        default:
            return {};
    }
}

} // namespace

WinUsbIpDualSenseServer::WinUsbIpDualSenseServer() {
    dualsense_default_calibration_05(calib_05_);
    dualsense_default_pairing_09(pair_09_, 0);
    dualsense_default_firmware_20(fw_20_);
    GamepadState neutral{};
    build_dualsense_usb_input_from_state(neutral, last_input_);
}

WinUsbIpDualSenseServer::~WinUsbIpDualSenseServer() {
    stop();
}

void WinUsbIpDualSenseServer::log(const std::string& msg) const {
    if (on_log) {
        on_log(msg);
    } else {
        std::cerr << "[WinUsbIpDualSenseServer] " << msg << std::endl;
    }
}

bool WinUsbIpDualSenseServer::start(uint16_t listen_port, const std::string& busid) {
    stop();

    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        busid_ = busid.empty() ? "1-1" : busid;
        active_config_ = 1;
        std::memset(alt_settings_, 0, sizeof(alt_settings_));
    }

    if (!listener_.listen_on(listen_port, "127.0.0.1")) {
        log("Failed to listen on 127.0.0.1:" + std::to_string(listen_port));
        return false;
    }

    uint16_t p = listener_.local_port();
    if (p == 0) {
        listener_.close();
        return false;
    }

    bound_port_.store(p);
    running_.store(true);
    accept_thread_ = std::thread(&WinUsbIpDualSenseServer::accept_loop, this);
    log("USB/IP DualSense server listening on 127.0.0.1:" + std::to_string(p) +
        " (busid=" + this->busid() + ")");
    return true;
}

void WinUsbIpDualSenseServer::stop() {
    bool was_running = running_.exchange(false);
    listener_.close();
    bound_port_.store(0);

    std::vector<std::shared_ptr<ClientSession>> conns_to_close;
    std::vector<std::thread> threads_to_join;
    {
        std::lock_guard<std::mutex> lk(session_mu_);
        active_session_.reset();
        conns_to_close = open_conns_;
        open_conns_.clear();
        threads_to_join.swap(conn_threads_);
    }

    for (auto& s : conns_to_close) {
        if (s) {
            s->alive.store(false);
            s->sock.close();
        }
    }

    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    for (auto& t : threads_to_join) {
        if (t.joinable()) {
            t.join();
        }
    }

    if (was_running) {
        log("USB/IP DualSense server stopped.");
    }
}

bool WinUsbIpDualSenseServer::is_running() const {
    return running_.load();
}

uint16_t WinUsbIpDualSenseServer::port() const {
    return bound_port_.load();
}

std::string WinUsbIpDualSenseServer::busid() const {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    return busid_;
}

void WinUsbIpDualSenseServer::set_feature_bundle(const std::vector<uint8_t>& tlv_bundle) {
    std::lock_guard<std::mutex> lk(cfg_mu_);

    dualsense_default_calibration_05(calib_05_);
    dualsense_default_pairing_09(pair_09_, 0);
    dualsense_default_firmware_20(fw_20_);
    extra_features_.clear();

    if (tlv_bundle.size() < 4 ||
        tlv_bundle[0] != 'R' || tlv_bundle[1] != 'G' ||
        tlv_bundle[2] != 'F' || tlv_bundle[3] != '1') {
        return;
    }

    size_t pos = 4;
    while (pos + 3 <= tlv_bundle.size()) {
        uint8_t rid = tlv_bundle[pos];
        uint16_t rlen = static_cast<uint16_t>(tlv_bundle[pos + 1]) |
                        (static_cast<uint16_t>(tlv_bundle[pos + 2]) << 8);
        pos += 3;
        if (pos + rlen > tlv_bundle.size()) break;
        if (rlen > 0) {
            const uint8_t* ptr = tlv_bundle.data() + pos;
            extra_features_[rid].assign(ptr, ptr + rlen);

            if (rid == 0x05 && validate_dualsense_calib_05(ptr, rlen)) {
                std::memset(calib_05_, 0, sizeof(calib_05_));
                std::memcpy(calib_05_, ptr, std::min<size_t>(rlen, sizeof(calib_05_)));
                if (rlen < sizeof(calib_05_)) {
                    uint32_t crc = ps_crc32(kPsCrcSeedBtFeature, calib_05_, 37);
                    detail::put_le32(calib_05_ + 37, crc);
                }
            } else if (rid == 0x09 && rlen >= 7 && ptr[0] == 0x09 && has_nonzero_bytes(ptr + 1, 6)) {
                std::memset(pair_09_, 0, sizeof(pair_09_));
                std::memcpy(pair_09_, ptr, std::min<size_t>(rlen, sizeof(pair_09_)));
            } else if (rid == 0x20 && rlen >= 46 && ptr[0] == 0x20) {
                std::memset(fw_20_, 0, sizeof(fw_20_));
                std::memcpy(fw_20_, ptr, std::min<size_t>(rlen, sizeof(fw_20_)));
            }
        }
        pos += rlen;
    }
}

void WinUsbIpDualSenseServer::push_input_report(const uint8_t* usb64, size_t len) {
    if (!usb64 || len == 0 || !running_.load()) return;

    std::vector<uint8_t> report(kDualSenseUsbInputSize, 0);
    std::memcpy(report.data(), usb64, std::min<size_t>(len, kDualSenseUsbInputSize));

    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        std::memcpy(last_input_, report.data(), kDualSenseUsbInputSize);
    }

    std::shared_ptr<ClientSession> session;
    {
        std::lock_guard<std::mutex> lk(session_mu_);
        session = active_session_;
    }
    if (!session || !session->alive.load()) return;

    PendingUrb urb{};
    bool have_pending = false;
    {
        std::lock_guard<std::mutex> qlk(session->queue_mu);
        if (!session->pending_int_in.empty()) {
            urb = session->pending_int_in.front();
            session->pending_int_in.pop_front();
            have_pending = true;
        } else {
            if (session->input_queue.size() >= kMaxInputQueue) {
                session->input_queue.pop_front();
            }
            session->input_queue.push_back(std::move(report));
            return;
        }
    }

    if (have_pending) {
        size_t send_len = std::min<size_t>(urb.length, report.size());
        if (!send_ret_submit(*session, urb.seqnum, urb.devid, kUsbIpDirIn, 4u,
                             0, static_cast<int32_t>(send_len), 0, 0,
                             report.data(), send_len)) {
            session->alive.store(false);
            session->sock.close();
        }
    }
}

void WinUsbIpDualSenseServer::reap_finished_threads() {
    std::vector<std::thread> to_join;
    {
        std::lock_guard<std::mutex> lk(session_mu_);
        std::vector<std::shared_ptr<ClientSession>> new_conns;
        std::vector<std::thread> new_threads;
        for (size_t i = 0; i < open_conns_.size(); ++i) {
            bool alive = open_conns_[i] && open_conns_[i]->alive.load();
            if (!alive) {
                if (i < conn_threads_.size() && conn_threads_[i].joinable()) {
                    to_join.push_back(std::move(conn_threads_[i]));
                }
            } else {
                new_conns.push_back(open_conns_[i]);
                if (i < conn_threads_.size()) {
                    new_threads.push_back(std::move(conn_threads_[i]));
                }
            }
        }
        open_conns_ = std::move(new_conns);
        conn_threads_ = std::move(new_threads);
    }
    for (auto& t : to_join) {
        if (t.joinable()) t.join();
    }
}

void WinUsbIpDualSenseServer::accept_loop() {
    while (running_.load() && listener_.valid()) {
        TcpSocket sock = listener_.accept_one(100);
        if (!sock.valid()) continue;

        reap_finished_threads();

        auto holder = std::make_shared<ClientSession>();
        holder->sock = std::move(sock);
        holder->alive.store(true);

        std::lock_guard<std::mutex> lk(session_mu_);
        if (!running_.load()) {
            holder->sock.close();
            break;
        }
        open_conns_.push_back(holder);
        conn_threads_.emplace_back(&WinUsbIpDualSenseServer::handle_connection,
                                   this, TcpSocket{}, holder);
    }
}

void WinUsbIpDualSenseServer::handle_connection(TcpSocket /*unused*/,
                                                std::shared_ptr<ClientSession> session) {
    while (running_.load() && session->alive.load() && session->sock.valid()) {
        if (!session->sock.poll_readable(100)) {
            continue;
        }

        uint8_t op_hdr[8]{};
        if (!session->sock.recv_all(op_hdr, sizeof(op_hdr), 2000)) {
            break;
        }

        uint16_t version = get_be16(op_hdr + 0);
        uint16_t command = get_be16(op_hdr + 2);
        if (version != kUsbIpVersion) {
            log("Rejected USB/IP client with unsupported version 0x" + std::to_string(version));
            break;
        }

        if (command == kOpReqDevlist) {
            if (!send_devlist_reply(session->sock)) break;
        } else if (command == kOpReqImport) {
            uint8_t busid_buf[32]{};
            if (!session->sock.recv_all(busid_buf, sizeof(busid_buf), 2000)) {
                break;
            }
            size_t len = 0;
            while (len < sizeof(busid_buf) && busid_buf[len] != '\0') ++len;
            std::string req_busid(reinterpret_cast<const char*>(busid_buf), len);

            if (req_busid != busid()) {
                log("OP_REQ_IMPORT rejected unknown busid: " + req_busid);
                (void)send_import_reply(session->sock, 1u);
                break;
            }

            std::shared_ptr<ClientSession> prev_active;
            {
                std::lock_guard<std::mutex> lk(session_mu_);
                prev_active = active_session_;
                active_session_ = session;
            }
            if (prev_active && prev_active != session) {
                prev_active->alive.store(false);
                prev_active->sock.close();
            }

            if (!send_import_reply(session->sock, 0u)) {
                break;
            }
            log("USB/IP client attached busid=" + req_busid);
            urb_loop(session);

            {
                std::lock_guard<std::mutex> lk(session_mu_);
                if (active_session_ == session) {
                    active_session_.reset();
                }
            }
            break;
        } else {
            log("Unknown USB/IP op command: 0x" + std::to_string(command));
            break;
        }
    }

    session->alive.store(false);
    session->sock.close();
}

void WinUsbIpDualSenseServer::urb_loop(const std::shared_ptr<ClientSession>& session) {
    while (running_.load() && session->alive.load() && session->sock.valid()) {
        if (!session->sock.poll_readable(100)) {
            continue;
        }

        uint8_t hdr[kUsbIpHeaderSize]{};
        if (!session->sock.recv_all(hdr, sizeof(hdr), 2000)) {
            break;
        }

        uint32_t command = get_be32(hdr + 0);
        uint32_t seqnum = get_be32(hdr + 4);
        uint32_t devid = get_be32(hdr + 8);
        uint32_t direction = get_be32(hdr + 12);
        uint32_t ep = get_be32(hdr + 16);

        if (command == kUsbIpCmdUnlink) {
            uint32_t target_seqnum = get_be32(hdr + 20);
            handle_unlink(session, seqnum, devid, direction, ep, target_seqnum);
            continue;
        }

        if (command != kUsbIpCmdSubmit) {
            log("Unexpected USB/IP URB command: " + std::to_string(command));
            break;
        }

        int32_t transfer_len = get_be32s(hdr + 24);
        int32_t start_frame = get_be32s(hdr + 28);
        int32_t number_of_packets = get_be32s(hdr + 32);
        const uint8_t* setup = hdr + 40;

        if (transfer_len < 0 || transfer_len > 1024 * 1024) {
            log("Invalid USB/IP transfer_buffer_length: " + std::to_string(transfer_len));
            break;
        }

        std::vector<uint8_t> out_payload;
        if (direction == kUsbIpDirOut && transfer_len > 0) {
            out_payload.resize(static_cast<size_t>(transfer_len));
            if (!session->sock.recv_all(out_payload.data(), out_payload.size(), 5000)) {
                break;
            }
        }

        std::vector<uint8_t> iso_descs;
        uint32_t iso_count = (number_of_packets > 0) ? static_cast<uint32_t>(number_of_packets) : 0u;
        if (iso_count > 4096u) {
            log("Invalid USB/IP number_of_packets: " + std::to_string(iso_count));
            break;
        }
        if (iso_count > 0) {
            iso_descs.resize(static_cast<size_t>(iso_count) * kUsbIpIsoDescSize);
            if (!session->sock.recv_all(iso_descs.data(), iso_descs.size(), 5000)) {
                break;
            }
        }

        if (ep == 0u) {
            if (!handle_control_urb(session, seqnum, devid, direction, transfer_len, setup, out_payload)) {
                break;
            }
        } else if (ep == 4u && direction == kUsbIpDirIn) {
            handle_interrupt_in(session, seqnum, devid, static_cast<uint32_t>(transfer_len));
        } else if (ep == 3u && direction == kUsbIpDirOut) {
            handle_interrupt_out(session, seqnum, devid, out_payload);
        } else if (ep == 1u && direction == kUsbIpDirOut) {
            handle_iso_out(session, seqnum, devid, start_frame, out_payload,
                           iso_descs.data(), iso_count);
        } else if (ep == 2u && direction == kUsbIpDirIn) {
            handle_iso_in(session, seqnum, devid, start_frame, transfer_len,
                          iso_descs.data(), iso_count);
        } else {
            if (!send_ret_submit(*session, seqnum, devid, direction, ep,
                                 kErrPipe, 0, 0, 0, nullptr, 0)) {
                break;
            }
        }
    }
}

bool WinUsbIpDualSenseServer::handle_control_urb(const std::shared_ptr<ClientSession>& session,
                                                 uint32_t seqnum,
                                                 uint32_t devid,
                                                 uint32_t direction,
                                                 int32_t transfer_len,
                                                 const uint8_t setup[8],
                                                 const std::vector<uint8_t>& out_payload) {
    uint8_t bmRequestType = setup[0];
    uint8_t bRequest = setup[1];
    uint16_t wValue = detail::get_le16(setup + 2);
    uint16_t wIndex = detail::get_le16(setup + 4);
    uint16_t wLength = detail::get_le16(setup + 6);

    const bool is_in = ((bmRequestType & 0x80u) != 0) || (direction == kUsbIpDirIn);
    const uint8_t req_type = (bmRequestType >> 5) & 0x03u; // 0=Std, 1=Class, 2=Vendor

    if (req_type == 0u) {
        // Standard USB Requests
        if (bRequest == 0x06u && is_in) {
            // GET_DESCRIPTOR
            uint8_t desc_type = static_cast<uint8_t>((wValue >> 8) & 0xFFu);
            uint8_t desc_idx = static_cast<uint8_t>(wValue & 0xFFu);
            std::vector<uint8_t> data;
            if (desc_type == 0x01u) {
                data = build_usb_device_descriptor();
            } else if (desc_type == 0x02u) {
                data = build_usb_config_descriptor();
            } else if (desc_type == 0x03u) {
                data = build_usb_string_descriptor(desc_idx);
            } else if (desc_type == 0x21u) {
                data = build_hid_descriptor();
            } else if (desc_type == 0x22u) {
                data.assign(kDualSenseUsbHidReportDesc,
                            kDualSenseUsbHidReportDesc + sizeof(kDualSenseUsbHidReportDesc));
            }

            if (data.empty()) {
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                       kErrPipe, 0, 0, 0, nullptr, 0);
            }
            size_t max_len = std::min<size_t>(wLength, static_cast<size_t>(transfer_len));
            size_t out_len = std::min<size_t>(data.size(), max_len);
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                   0, static_cast<int32_t>(out_len), 0, 0,
                                   data.data(), out_len);
        }

        if (bRequest == 0x00u && is_in) {
            // GET_STATUS
            uint8_t status_bytes[2] = {0x00, 0x00};
            size_t out_len = std::min<size_t>({sizeof(status_bytes), wLength,
                                               static_cast<size_t>(transfer_len)});
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                   0, static_cast<int32_t>(out_len), 0, 0,
                                   status_bytes, out_len);
        }

        if (bRequest == 0x08u && is_in) {
            // GET_CONFIGURATION
            uint8_t cfg = 1;
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                cfg = active_config_;
            }
            size_t out_len = std::min<size_t>({1u, wLength, static_cast<size_t>(transfer_len)});
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                   0, static_cast<int32_t>(out_len), 0, 0, &cfg, out_len);
        }

        if (bRequest == 0x09u && !is_in) {
            // SET_CONFIGURATION
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                active_config_ = static_cast<uint8_t>(wValue & 0xFFu);
            }
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 0u,
                                   0, static_cast<int32_t>(out_payload.size()), 0, 0, nullptr, 0);
        }

        if (bRequest == 0x0Au && is_in) {
            // GET_INTERFACE
            uint8_t alt = 0;
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                if (wIndex < 4u) alt = alt_settings_[wIndex];
            }
            size_t out_len = std::min<size_t>({1u, wLength, static_cast<size_t>(transfer_len)});
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                   0, static_cast<int32_t>(out_len), 0, 0, &alt, out_len);
        }

        if (bRequest == 0x0Bu && !is_in) {
            // SET_INTERFACE
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                if (wIndex < 4u) alt_settings_[wIndex] = static_cast<uint8_t>(wValue & 0xFFu);
            }
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 0u,
                                   0, static_cast<int32_t>(out_payload.size()), 0, 0, nullptr, 0);
        }

        if ((bRequest == 0x01u || bRequest == 0x03u || bRequest == 0x05u) && !is_in) {
            // CLEAR_FEATURE / SET_FEATURE / SET_ADDRESS
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 0u,
                                   0, static_cast<int32_t>(out_payload.size()), 0, 0, nullptr, 0);
        }

        return send_ret_submit(*session, seqnum, devid, direction, 0u,
                               kErrPipe, 0, 0, 0, nullptr, 0);
    }

    if (req_type == 1u) {
        // Class Requests: HID (IF 3) or UAC1 Audio (IF 0/1/2 or ep 0x01/0x82)
        const uint8_t recip = bmRequestType & 0x1Fu; // 1=Interface, 2=Endpoint
        if (recip == 1u && wIndex == 3u) {
            // HID Class on Interface 3
            if (bRequest == 0x01u && is_in) {
                // HID GET_REPORT: wValue = (report_type << 8) | report_id
                uint8_t rtype = static_cast<uint8_t>((wValue >> 8) & 0xFFu);
                uint8_t rid = static_cast<uint8_t>(wValue & 0xFFu);
                if (rtype == 0x03u) {
                    std::vector<uint8_t> feat = get_feature_report(rid, wLength);
                    if (feat.empty()) {
                        return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                               kErrPipe, 0, 0, 0, nullptr, 0);
                    }
                    size_t out_len = std::min<size_t>(
                        feat.size(),
                        std::min<size_t>(wLength, static_cast<size_t>(transfer_len)));
                    return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                           0, static_cast<int32_t>(out_len), 0, 0,
                                           feat.data(), out_len);
                }
                if (rtype == 0x01u && rid == 0x01u) {
                    uint8_t snap[kDualSenseUsbInputSize]{};
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu_);
                        std::memcpy(snap, last_input_, sizeof(snap));
                    }
                    size_t out_len = std::min<size_t>(
                        sizeof(snap),
                        std::min<size_t>(wLength, static_cast<size_t>(transfer_len)));
                    return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                           0, static_cast<int32_t>(out_len), 0, 0,
                                           snap, out_len);
                }
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                       kErrPipe, 0, 0, 0, nullptr, 0);
            }

            if (bRequest == 0x09u && !is_in) {
                // HID SET_REPORT
                uint8_t rtype = static_cast<uint8_t>((wValue >> 8) & 0xFFu);
                uint8_t rid = static_cast<uint8_t>(wValue & 0xFFu);
                if (rtype == 0x02u &&
                    (rid == 0x02u || (!out_payload.empty() && out_payload[0] == 0x02u))) {
                    uint8_t usb48[kDualSenseUsbOutputSize]{};
                    usb48[0] = 0x02u;
                    if (!out_payload.empty()) {
                        if (out_payload[0] == 0x02u) {
                            std::memcpy(usb48, out_payload.data(),
                                        std::min<size_t>(out_payload.size(), sizeof(usb48)));
                        } else {
                            std::memcpy(usb48 + 1, out_payload.data(),
                                        std::min<size_t>(out_payload.size(), sizeof(usb48) - 1));
                        }
                    }
                    if (on_raw_hid_out) {
                        on_raw_hid_out(usb48, sizeof(usb48));
                    }
                }
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 0u,
                                       0, static_cast<int32_t>(out_payload.size()), 0, 0,
                                       nullptr, 0);
            }

            if (bRequest == 0x02u && is_in) {
                // GET_IDLE
                uint8_t idle = 0;
                size_t out_len = std::min<size_t>({1u, wLength, static_cast<size_t>(transfer_len)});
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                       0, static_cast<int32_t>(out_len), 0, 0, &idle, out_len);
            }
            if (bRequest == 0x0Au && !is_in) {
                // SET_IDLE
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 0u,
                                       0, static_cast<int32_t>(out_payload.size()), 0, 0,
                                       nullptr, 0);
            }
            if (bRequest == 0x03u && is_in) {
                // GET_PROTOCOL
                uint8_t proto = 1;
                size_t out_len = std::min<size_t>({1u, wLength, static_cast<size_t>(transfer_len)});
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                       0, static_cast<int32_t>(out_len), 0, 0, &proto, out_len);
            }
            if (bRequest == 0x0Bu && !is_in) {
                // SET_PROTOCOL
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 0u,
                                       0, static_cast<int32_t>(out_payload.size()), 0, 0,
                                       nullptr, 0);
            }
        } else {
            // UAC1 Audio Class Requests (sampling freq / volume / etc.)
            if (is_in) {
                size_t out_len = std::min<size_t>(wLength, static_cast<size_t>(transfer_len));
                std::vector<uint8_t> resp(out_len, 0);
                if (out_len == 3 && (wValue >> 8) == 0x01u) {
                    // SAMPLING_FREQ_CONTROL = 48000 Hz
                    resp[0] = 0x80;
                    resp[1] = 0xBB;
                    resp[2] = 0x00;
                }
                return send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 0u,
                                       0, static_cast<int32_t>(out_len), 0, 0,
                                       resp.data(), out_len);
            }
            return send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 0u,
                                   0, static_cast<int32_t>(out_payload.size()), 0, 0,
                                   nullptr, 0);
        }
    }

    return send_ret_submit(*session, seqnum, devid, direction, 0u,
                           kErrPipe, 0, 0, 0, nullptr, 0);
}

void WinUsbIpDualSenseServer::handle_interrupt_in(const std::shared_ptr<ClientSession>& session,
                                                  uint32_t seqnum,
                                                  uint32_t devid,
                                                  uint32_t transfer_len) {
    std::vector<uint8_t> queued;
    bool have_report = false;
    {
        std::lock_guard<std::mutex> qlk(session->queue_mu);
        if (!session->input_queue.empty()) {
            queued = std::move(session->input_queue.front());
            session->input_queue.pop_front();
            have_report = true;
        } else {
            if (session->pending_int_in.size() >= kMaxPendingQueue) {
                PendingUrb dropped = session->pending_int_in.front();
                session->pending_int_in.pop_front();
                // Keep queue bounded without losing protocol sync
                (void)dropped;
            }
            session->pending_int_in.push_back(PendingUrb{seqnum, devid, transfer_len});
        }
    }

    if (have_report) {
        size_t send_len = std::min<size_t>(transfer_len, queued.size());
        if (!send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 4u,
                             0, static_cast<int32_t>(send_len), 0, 0,
                             queued.data(), send_len)) {
            session->alive.store(false);
            session->sock.close();
        }
    }
}

void WinUsbIpDualSenseServer::handle_interrupt_out(const std::shared_ptr<ClientSession>& session,
                                                   uint32_t seqnum,
                                                   uint32_t devid,
                                                   const std::vector<uint8_t>& out_payload) {
    uint8_t usb48[kDualSenseUsbOutputSize]{};
    usb48[0] = 0x02u;
    if (!out_payload.empty()) {
        if (out_payload[0] == 0x02u) {
            std::memcpy(usb48, out_payload.data(),
                        std::min<size_t>(out_payload.size(), sizeof(usb48)));
        } else {
            std::memcpy(usb48 + 1, out_payload.data(),
                        std::min<size_t>(out_payload.size(), sizeof(usb48) - 1));
        }
    }

    if (on_raw_hid_out) {
        on_raw_hid_out(usb48, sizeof(usb48));
    }

    if (!send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 3u,
                         0, static_cast<int32_t>(out_payload.size()), 0, 0,
                         nullptr, 0)) {
        session->alive.store(false);
        session->sock.close();
    }
}

void WinUsbIpDualSenseServer::handle_iso_out(const std::shared_ptr<ClientSession>& session,
                                             uint32_t seqnum,
                                             uint32_t devid,
                                             int32_t start_frame,
                                             const std::vector<uint8_t>& out_payload,
                                             const uint8_t* iso_desc_bytes,
                                             uint32_t num_packets) {
    std::vector<uint8_t> reply_iso(static_cast<size_t>(num_packets) * kUsbIpIsoDescSize, 0);
    uint32_t total_actual = 0;

    for (uint32_t i = 0; i < num_packets; ++i) {
        const uint8_t* src = iso_desc_bytes + static_cast<size_t>(i) * kUsbIpIsoDescSize;
        uint8_t* dst = reply_iso.data() + static_cast<size_t>(i) * kUsbIpIsoDescSize;

        uint32_t offset = get_be32(src + 0);
        uint32_t length = get_be32(src + 4);

        uint32_t actual = 0;
        int32_t pkt_status = 0;
        if (static_cast<size_t>(offset) <= out_payload.size() &&
            static_cast<size_t>(length) <= out_payload.size() - static_cast<size_t>(offset)) {
            actual = length;
            size_t frames = static_cast<size_t>(length) / 8u; // 4ch * 2B = 8B/frame
            const uint8_t* pcm_bytes = out_payload.data() + offset;
            for (size_t f = 0; f < frames; ++f) {
                for (int c = 0; c < 4; ++c) {
                    session->haptic_accum.push_back(detail::get_le16s(pcm_bytes + f * 8u + static_cast<size_t>(c) * 2u));
                }
            }
            while (session->haptic_accum.size() >= kHapticChunkFrames * 4u) {
                if (on_haptic_audio_4ch) {
                    on_haptic_audio_4ch(session->haptic_accum.data(), kHapticChunkFrames);
                }
                session->haptic_accum.erase(
                    session->haptic_accum.begin(),
                    session->haptic_accum.begin() + static_cast<ptrdiff_t>(kHapticChunkFrames * 4u));
            }
        } else {
            pkt_status = kErrInval;
        }

        total_actual += actual;
        put_be32(dst + 0, offset);
        put_be32(dst + 4, length);
        put_be32(dst + 8, actual);
        put_be32s(dst + 12, pkt_status);
    }

    if (!send_ret_submit(*session, seqnum, devid, kUsbIpDirOut, 1u,
                         0, static_cast<int32_t>(total_actual), start_frame,
                         static_cast<int32_t>(num_packets),
                         nullptr, 0, reply_iso.data(), reply_iso.size())) {
        session->alive.store(false);
        session->sock.close();
    }
}

void WinUsbIpDualSenseServer::handle_iso_in(const std::shared_ptr<ClientSession>& session,
                                            uint32_t seqnum,
                                            uint32_t devid,
                                            int32_t start_frame,
                                            int32_t transfer_len,
                                            const uint8_t* iso_desc_bytes,
                                            uint32_t num_packets) {
    size_t buf_len = (transfer_len > 0) ? static_cast<size_t>(transfer_len) : 0u;
    std::vector<uint8_t> silence(buf_len, 0);
    std::vector<uint8_t> reply_iso(static_cast<size_t>(num_packets) * kUsbIpIsoDescSize, 0);
    uint32_t total_actual = 0;

    for (uint32_t i = 0; i < num_packets; ++i) {
        const uint8_t* src = iso_desc_bytes + static_cast<size_t>(i) * kUsbIpIsoDescSize;
        uint8_t* dst = reply_iso.data() + static_cast<size_t>(i) * kUsbIpIsoDescSize;
        uint32_t offset = get_be32(src + 0);
        uint32_t length = get_be32(src + 4);
        uint32_t actual = (static_cast<size_t>(offset) <= buf_len &&
                           static_cast<size_t>(length) <= buf_len - static_cast<size_t>(offset))
                              ? length
                              : 0u;
        total_actual += actual;
        put_be32(dst + 0, offset);
        put_be32(dst + 4, length);
        put_be32(dst + 8, actual);
        put_be32s(dst + 12, 0);
    }

    size_t send_bytes = std::min<size_t>(total_actual, silence.size());
    if (!send_ret_submit(*session, seqnum, devid, kUsbIpDirIn, 2u,
                         0, static_cast<int32_t>(send_bytes), start_frame,
                         static_cast<int32_t>(num_packets),
                         silence.data(), send_bytes, reply_iso.data(), reply_iso.size())) {
        session->alive.store(false);
        session->sock.close();
    }
}

void WinUsbIpDualSenseServer::handle_unlink(const std::shared_ptr<ClientSession>& session,
                                            uint32_t cmd_seqnum,
                                            uint32_t devid,
                                            uint32_t direction,
                                            uint32_t ep,
                                            uint32_t target_seqnum) {
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> qlk(session->queue_mu);
        for (auto it = session->pending_int_in.begin(); it != session->pending_int_in.end(); ++it) {
            if (it->seqnum == target_seqnum) {
                session->pending_int_in.erase(it);
                cancelled = true;
                break;
            }
        }
    }

    int32_t status = cancelled ? kErrConnReset : 0;
    if (!send_ret_unlink(*session, cmd_seqnum, devid, direction, ep, status)) {
        session->alive.store(false);
        session->sock.close();
    }
}

bool WinUsbIpDualSenseServer::send_devlist_reply(TcpSocket& sock) {
    // 8B op_common + 4B ndev + 312B device + 16B (4 interfaces * 4B) = 340B
    std::vector<uint8_t> pkt(8 + 4 + kUsbIpDeviceRecordSize + 16, 0);
    put_be16(pkt.data() + 0, kUsbIpVersion);
    put_be16(pkt.data() + 2, kOpRepDevlist);
    put_be32(pkt.data() + 4, 0u); // status = 0
    put_be32(pkt.data() + 8, 1u); // ndev = 1
    build_device_record(busid(), pkt.data() + 12);

    uint8_t* ifaces = pkt.data() + 12 + kUsbIpDeviceRecordSize;
    // IF 0: AudioControl
    ifaces[0] = 0x01; ifaces[1] = 0x01; ifaces[2] = 0x00; ifaces[3] = 0x00;
    // IF 1: AudioStreaming Out
    ifaces[4] = 0x01; ifaces[5] = 0x02; ifaces[6] = 0x00; ifaces[7] = 0x00;
    // IF 2: AudioStreaming In
    ifaces[8] = 0x01; ifaces[9] = 0x02; ifaces[10] = 0x00; ifaces[11] = 0x00;
    // IF 3: HID
    ifaces[12] = 0x03; ifaces[13] = 0x00; ifaces[14] = 0x00; ifaces[15] = 0x00;

    return sock.send_all(pkt.data(), pkt.size());
}

bool WinUsbIpDualSenseServer::send_import_reply(TcpSocket& sock, uint32_t status) {
    if (status != 0u) {
        uint8_t hdr[8]{};
        put_be16(hdr + 0, kUsbIpVersion);
        put_be16(hdr + 2, kOpRepImport);
        put_be32(hdr + 4, status);
        return sock.send_all(hdr, sizeof(hdr));
    }

    std::vector<uint8_t> pkt(8 + kUsbIpDeviceRecordSize, 0);
    put_be16(pkt.data() + 0, kUsbIpVersion);
    put_be16(pkt.data() + 2, kOpRepImport);
    put_be32(pkt.data() + 4, 0u);
    build_device_record(busid(), pkt.data() + 8);
    return sock.send_all(pkt.data(), pkt.size());
}

bool WinUsbIpDualSenseServer::send_ret_submit(ClientSession& session,
                                              uint32_t seqnum,
                                              uint32_t devid,
                                              uint32_t direction,
                                              uint32_t ep,
                                              int32_t status,
                                              int32_t actual_length,
                                              int32_t start_frame,
                                              int32_t number_of_packets,
                                              const uint8_t* payload,
                                              size_t payload_len,
                                              const uint8_t* iso_descs,
                                              size_t iso_descs_len) {
    std::vector<uint8_t> pkt(kUsbIpHeaderSize + payload_len + iso_descs_len, 0);
    put_be32(pkt.data() + 0, kUsbIpRetSubmit);
    put_be32(pkt.data() + 4, seqnum);
    put_be32(pkt.data() + 8, devid);
    put_be32(pkt.data() + 12, direction);
    put_be32(pkt.data() + 16, ep);
    put_be32s(pkt.data() + 20, status);
    put_be32s(pkt.data() + 24, actual_length);
    put_be32s(pkt.data() + 28, start_frame);
    put_be32s(pkt.data() + 32, number_of_packets);
    put_be32s(pkt.data() + 36, 0); // error_count

    if (payload && payload_len > 0) {
        std::memcpy(pkt.data() + kUsbIpHeaderSize, payload, payload_len);
    }
    if (iso_descs && iso_descs_len > 0) {
        std::memcpy(pkt.data() + kUsbIpHeaderSize + payload_len, iso_descs, iso_descs_len);
    }

    std::lock_guard<std::mutex> lk(session.send_mu);
    return session.sock.send_all(pkt.data(), pkt.size());
}

bool WinUsbIpDualSenseServer::send_ret_unlink(ClientSession& session,
                                              uint32_t seqnum,
                                              uint32_t devid,
                                              uint32_t direction,
                                              uint32_t ep,
                                              int32_t status) {
    uint8_t pkt[kUsbIpHeaderSize]{};
    put_be32(pkt + 0, kUsbIpRetUnlink);
    put_be32(pkt + 4, seqnum);
    put_be32(pkt + 8, devid);
    put_be32(pkt + 12, direction);
    put_be32(pkt + 16, ep);
    put_be32s(pkt + 20, status);

    std::lock_guard<std::mutex> lk(session.send_mu);
    return session.sock.send_all(pkt, sizeof(pkt));
}

std::vector<uint8_t> WinUsbIpDualSenseServer::get_feature_report(uint8_t report_id,
                                                                   uint16_t wLength) const {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    if (report_id == 0x05u) {
        return std::vector<uint8_t>(calib_05_, calib_05_ + sizeof(calib_05_));
    }
    if (report_id == 0x09u) {
        return std::vector<uint8_t>(pair_09_, pair_09_ + sizeof(pair_09_));
    }
    if (report_id == 0x20u) {
        return std::vector<uint8_t>(fw_20_, fw_20_ + sizeof(fw_20_));
    }
    auto it = extra_features_.find(report_id);
    if (it != extra_features_.end() && !it->second.empty()) {
        return it->second;
    }
    size_t sz = dualsense_feature_default_size(report_id);
    if (sz == 0) {
        if (wLength == 0) return {};
        sz = std::min<size_t>(wLength, 64u);
    }
    std::vector<uint8_t> out(sz, 0);
    out[0] = report_id;
    return out;
}

} // namespace novadesk
