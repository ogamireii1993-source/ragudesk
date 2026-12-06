#include "../core/dualsense_hid.hpp"
#include "../core/gamepad_protocol.hpp"
#include "../core/net_socket.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../platform/windows/win_usbip_dualsense.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace novadesk;

namespace {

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

struct UsbIpRet {
    uint32_t command = 0;
    uint32_t seqnum = 0;
    uint32_t devid = 0;
    uint32_t direction = 0;
    uint32_t ep = 0;
    int32_t status = 0;
    int32_t actual_length = 0;
    int32_t start_frame = 0;
    int32_t number_of_packets = 0;
    int32_t error_count = 0;
    std::vector<uint8_t> payload;
    std::vector<uint8_t> iso_descs;
};

bool send_cmd_submit(TcpSocket& sock,
                     uint32_t seqnum,
                     uint32_t direction,
                     uint32_t ep,
                     int32_t transfer_len,
                     int32_t number_of_packets,
                     const uint8_t setup[8],
                     const uint8_t* out_data,
                     size_t out_len,
                     const uint8_t* iso_descs = nullptr,
                     size_t iso_descs_len = 0) {
    std::vector<uint8_t> pkt(48 + out_len + iso_descs_len, 0);
    put_be32(pkt.data() + 0, 1u); // USBIP_CMD_SUBMIT
    put_be32(pkt.data() + 4, seqnum);
    put_be32(pkt.data() + 8, 0x00010001u);
    put_be32(pkt.data() + 12, direction);
    put_be32(pkt.data() + 16, ep);
    put_be32(pkt.data() + 20, 0u); // transfer_flags
    put_be32s(pkt.data() + 24, transfer_len);
    put_be32s(pkt.data() + 28, 0); // start_frame
    put_be32s(pkt.data() + 32, number_of_packets);
    put_be32s(pkt.data() + 36, 1); // interval
    if (setup) {
        std::memcpy(pkt.data() + 40, setup, 8);
    }
    if (out_data && out_len > 0) {
        std::memcpy(pkt.data() + 48, out_data, out_len);
    }
    if (iso_descs && iso_descs_len > 0) {
        std::memcpy(pkt.data() + 48 + out_len, iso_descs, iso_descs_len);
    }
    return sock.send_all(pkt.data(), pkt.size());
}

bool send_cmd_unlink(TcpSocket& sock,
                     uint32_t seqnum,
                     uint32_t direction,
                     uint32_t ep,
                     uint32_t target_seqnum) {
    uint8_t pkt[48]{};
    put_be32(pkt + 0, 2u); // USBIP_CMD_UNLINK
    put_be32(pkt + 4, seqnum);
    put_be32(pkt + 8, 0x00010001u);
    put_be32(pkt + 12, direction);
    put_be32(pkt + 16, ep);
    put_be32(pkt + 20, target_seqnum);
    return sock.send_all(pkt, sizeof(pkt));
}

bool recv_usbip_ret(TcpSocket& sock, UsbIpRet& out, int timeout_ms = 3000) {
    uint8_t hdr[48]{};
    if (!sock.recv_all(hdr, sizeof(hdr), timeout_ms)) return false;
    out = UsbIpRet{};
    out.command = get_be32(hdr + 0);
    out.seqnum = get_be32(hdr + 4);
    out.devid = get_be32(hdr + 8);
    out.direction = get_be32(hdr + 12);
    out.ep = get_be32(hdr + 16);
    out.status = get_be32s(hdr + 20);
    out.actual_length = get_be32s(hdr + 24);
    out.start_frame = get_be32s(hdr + 28);
    out.number_of_packets = get_be32s(hdr + 32);
    out.error_count = get_be32s(hdr + 36);

    if (out.command == 3u && out.direction == 1u && out.actual_length > 0) {
        out.payload.resize(static_cast<size_t>(out.actual_length));
        if (!sock.recv_all(out.payload.data(), out.payload.size(), timeout_ms)) return false;
    }
    if (out.command == 3u && out.number_of_packets > 0) {
        out.iso_descs.resize(static_cast<size_t>(out.number_of_packets) * 16u);
        if (!sock.recv_all(out.iso_descs.data(), out.iso_descs.size(), timeout_ms)) return false;
    }
    return true;
}

std::vector<uint8_t> control_in(TcpSocket& sock,
                                uint32_t seqnum,
                                uint8_t bmRequestType,
                                uint8_t bRequest,
                                uint16_t wValue,
                                uint16_t wIndex,
                                uint16_t wLength) {
    uint8_t setup[8]{};
    setup[0] = bmRequestType;
    setup[1] = bRequest;
    detail::put_le16(setup + 2, wValue);
    detail::put_le16(setup + 4, wIndex);
    detail::put_le16(setup + 6, wLength);

    assert(send_cmd_submit(sock, seqnum, 1u, 0u, wLength, 0, setup, nullptr, 0));
    UsbIpRet ret;
    assert(recv_usbip_ret(sock, ret));
    assert(ret.command == 3u);
    assert(ret.seqnum == seqnum);
    assert(ret.status == 0);
    return ret.payload;
}

std::string decode_utf16_usb_string(const std::vector<uint8_t>& desc) {
    assert(desc.size() >= 2);
    assert(desc[1] == 0x03);
    std::string out;
    for (size_t i = 2; i + 1 < desc.size(); i += 2) {
        out.push_back(static_cast<char>(desc[i]));
    }
    return out;
}

void append_tlv(std::vector<uint8_t>& blob, uint8_t rid, const std::vector<uint8_t>& data) {
    if (blob.empty()) {
        blob = {'R', 'G', 'F', '1'};
    }
    blob.push_back(rid);
    blob.push_back(static_cast<uint8_t>(data.size() & 0xFFu));
    blob.push_back(static_cast<uint8_t>((data.size() >> 8) & 0xFFu));
    blob.insert(blob.end(), data.begin(), data.end());
}

} // namespace

int main() {
    WinUsbIpDualSenseServer server;

    std::mutex out_mu;
    std::condition_variable out_cv;
    std::vector<std::vector<uint8_t>> received_hid_out;
    std::vector<std::vector<int16_t>> received_haptic_pcm;

    server.on_raw_hid_out = [&](const uint8_t* usb48, size_t len) {
        std::lock_guard<std::mutex> lk(out_mu);
        received_hid_out.emplace_back(usb48, usb48 + len);
        out_cv.notify_all();
    };
    server.on_haptic_audio_4ch = [&](const int16_t* pcm_4ch, size_t frames) {
        std::lock_guard<std::mutex> lk(out_mu);
        received_haptic_pcm.emplace_back(pcm_4ch, pcm_4ch + frames * 4u);
        out_cv.notify_all();
    };

    assert(server.start(0, "1-1"));
    assert(server.is_running());
    uint16_t port = server.port();
    assert(port != 0);

    // 1. Test OP_REQ_DEVLIST
    {
        TcpSocket s = TcpSocket::connect_to("127.0.0.1", port);
        assert(s.valid());

        uint8_t req[8]{};
        put_be16(req + 0, 0x0111u);
        put_be16(req + 2, 0x8005u);
        put_be32(req + 4, 0u);
        assert(s.send_all(req, sizeof(req)));

        uint8_t rep[8 + 4 + 312 + 16]{};
        assert(s.recv_all(rep, sizeof(rep), 3000));
        assert(get_be16(rep + 0) == 0x0111u);
        assert(get_be16(rep + 2) == 0x0005u);
        assert(get_be32(rep + 4) == 0u);
        assert(get_be32(rep + 8) == 1u); // ndev = 1

        const uint8_t* dev = rep + 12;
        assert(std::string(reinterpret_cast<const char*>(dev + 256)) == "1-1");
        assert(get_be32(dev + 296) == 2u); // USBIP_SPEED_FULL
        assert(get_be16(dev + 300) == 0x054Cu);
        assert(get_be16(dev + 302) == 0x0CE6u);
        assert(get_be16(dev + 304) == 0x0100u);
        assert(dev[311] == 4); // bNumInterfaces == 4

        const uint8_t* ifs = dev + 312;
        assert(ifs[0] == 0x01 && ifs[1] == 0x01); // IF 0 AudioControl
        assert(ifs[4] == 0x01 && ifs[5] == 0x02); // IF 1 AudioStreaming Out
        assert(ifs[8] == 0x01 && ifs[9] == 0x02); // IF 2 AudioStreaming In
        assert(ifs[12] == 0x03 && ifs[13] == 0x00); // IF 3 HID
    }

    // 2a. Test OP_REQ_IMPORT rejection for bad busid
    {
        TcpSocket s = TcpSocket::connect_to("127.0.0.1", port);
        assert(s.valid());
        uint8_t req[40]{};
        put_be16(req + 0, 0x0111u);
        put_be16(req + 2, 0x8003u);
        std::memcpy(req + 8, "9-9", 3);
        assert(s.send_all(req, sizeof(req)));
        uint8_t rep[8]{};
        assert(s.recv_all(rep, sizeof(rep), 3000));
        assert(get_be16(rep + 2) == 0x0003u);
        assert(get_be32(rep + 4) != 0u);
    }

    // 2b. Test OP_REQ_IMPORT success + all USB descriptors + URBs
    TcpSocket sock = TcpSocket::connect_to("127.0.0.1", port);
    assert(sock.valid());
    {
        uint8_t req[40]{};
        put_be16(req + 0, 0x0111u);
        put_be16(req + 2, 0x8003u);
        std::memcpy(req + 8, "1-1", 3);
        assert(sock.send_all(req, sizeof(req)));

        uint8_t rep[8 + 312]{};
        assert(sock.recv_all(rep, sizeof(rep), 3000));
        assert(get_be16(rep + 0) == 0x0111u);
        assert(get_be16(rep + 2) == 0x0003u);
        assert(get_be32(rep + 4) == 0u);
        assert(get_be16(rep + 8 + 300) == 0x054Cu);
        assert(get_be16(rep + 8 + 302) == 0x0CE6u);
    }

    uint32_t seq = 1;

    // 3. GET_DESCRIPTOR: Device, Config, Strings, HID Report
    {
        auto dev_desc = control_in(sock, seq++, 0x80, 0x06, 0x0100, 0, 18);
        assert(dev_desc.size() == 18);
        assert(dev_desc[0] == 18 && dev_desc[1] == 0x01);
        assert(dev_desc[4] == 0x00); // bDeviceClass
        assert(dev_desc[7] == 64);   // MaxPacketSize0
        assert(detail::get_le16(dev_desc.data() + 8) == 0x054Cu);
        assert(detail::get_le16(dev_desc.data() + 10) == 0x0CE6u);
        assert(dev_desc[14] == 1 && dev_desc[15] == 2 && dev_desc[16] == 3);
        assert(dev_desc[17] == 1);

        auto cfg_hdr = control_in(sock, seq++, 0x80, 0x06, 0x0200, 0, 9);
        assert(cfg_hdr.size() == 9);
        uint16_t total_len = detail::get_le16(cfg_hdr.data() + 2);
        assert(total_len > 9);
        assert(cfg_hdr[4] == 4); // 4 interfaces

        auto cfg = control_in(sock, seq++, 0x80, 0x06, 0x0200, 0, total_len);
        assert(cfg.size() == total_len);

        std::unordered_set<uint8_t> ifaces;
        std::unordered_set<uint8_t> endpoints;
        size_t pos = 0;
        while (pos < cfg.size()) {
            uint8_t blen = cfg[pos];
            uint8_t btype = cfg[pos + 1];
            assert(blen >= 2 && pos + blen <= cfg.size());
            if (btype == 0x04 && blen >= 9) {
                ifaces.insert(cfg[pos + 2]);
            } else if (btype == 0x05 && blen >= 7) {
                endpoints.insert(cfg[pos + 2]);
            }
            pos += blen;
        }
        assert(pos == cfg.size());
        assert(ifaces.count(0) && ifaces.count(1) && ifaces.count(2) && ifaces.count(3));
        assert(endpoints.count(0x01) && endpoints.count(0x82) &&
               endpoints.count(0x84) && endpoints.count(0x03));

        auto str0 = control_in(sock, seq++, 0x80, 0x06, 0x0300, 0x0000, 255);
        assert(str0.size() == 4 && detail::get_le16(str0.data() + 2) == 0x0409u);
        auto str1 = control_in(sock, seq++, 0x80, 0x06, 0x0301, 0x0409, 255);
        assert(decode_utf16_usb_string(str1) == "Sony Interactive Entertainment");
        auto str2 = control_in(sock, seq++, 0x80, 0x06, 0x0302, 0x0409, 255);
        assert(decode_utf16_usb_string(str2) == "DualSense Wireless Controller");
        auto str3 = control_in(sock, seq++, 0x80, 0x06, 0x0303, 0x0409, 255);
        assert(decode_utf16_usb_string(str3) == "RGDS0001");

        auto rpt_desc = control_in(sock, seq++, 0x81, 0x06, 0x2200, 3, 273);
        assert(rpt_desc.size() == sizeof(kDualSenseUsbHidReportDesc));
        assert(std::memcmp(rpt_desc.data(), kDualSenseUsbHidReportDesc,
                           sizeof(kDualSenseUsbHidReportDesc)) == 0);
    }

    // 4. GET_REPORT Feature 0x05, 0x09, 0x20 (default + RGF1 bundle)
    {
        auto f05_def = control_in(sock, seq++, 0xA1, 0x01, 0x0305, 3, 41);
        auto f09_def = control_in(sock, seq++, 0xA1, 0x01, 0x0309, 3, 20);
        auto f20_def = control_in(sock, seq++, 0xA1, 0x01, 0x0320, 3, 64);
        assert(f05_def.size() == 41 && f05_def[0] == 0x05);
        assert(f09_def.size() == 20 && f09_def[0] == 0x09);
        assert(f20_def.size() == 64 && f20_def[0] == 0x20);

        uint8_t custom05[kDualSenseCalib05Size]{};
        dualsense_default_calibration_05(custom05);
        detail::put_le16s(custom05 + 1, 12); // custom gyro pitch bias
        uint32_t crc05 = ps_crc32(kPsCrcSeedBtFeature, custom05, 37);
        detail::put_le32(custom05 + 37, crc05);

        uint8_t custom09[kDualSensePairing09Size]{};
        dualsense_default_pairing_09(custom09, 2);
        custom09[1] = 0xAA;
        custom09[2] = 0xBB;
        custom09[3] = 0xCC;

        uint8_t custom20[kDualSenseFirmware20Size]{};
        dualsense_default_firmware_20(custom20);
        detail::put_le32(custom20 + 28, 0x00020500u);

        std::vector<uint8_t> bundle;
        append_tlv(bundle, 0x05, std::vector<uint8_t>(custom05, custom05 + sizeof(custom05)));
        append_tlv(bundle, 0x09, std::vector<uint8_t>(custom09, custom09 + sizeof(custom09)));
        append_tlv(bundle, 0x20, std::vector<uint8_t>(custom20, custom20 + sizeof(custom20)));
        server.set_feature_bundle(bundle);

        auto f05_new = control_in(sock, seq++, 0xA1, 0x01, 0x0305, 3, 41);
        auto f09_new = control_in(sock, seq++, 0xA1, 0x01, 0x0309, 3, 20);
        auto f20_new = control_in(sock, seq++, 0xA1, 0x01, 0x0320, 3, 64);
        assert(f05_new.size() == sizeof(custom05) &&
               std::memcmp(f05_new.data(), custom05, sizeof(custom05)) == 0);
        assert(f09_new.size() == sizeof(custom09) &&
               std::memcmp(f09_new.data(), custom09, sizeof(custom09)) == 0);
        assert(f20_new.size() == sizeof(custom20) &&
               std::memcmp(f20_new.data(), custom20, sizeof(custom20)) == 0);
    }

    // 5. Interrupt IN ep=4 (push + pending URB, and CMD_UNLINK cancellation)
    {
        uint8_t in_rep[64]{};
        GamepadState st{};
        st.buttons = GP_BTN_CROSS | GP_BTN_R1;
        st.lx = 16000;
        st.rt = 50000;
        st.seq = 42;
        build_dualsense_usb_input_from_state(st, in_rep);

        // 5a. Submit Interrupt IN URB first (queued), then push_input_report()
        uint32_t urb_seq = seq++;
        assert(send_cmd_submit(sock, urb_seq, 1u, 4u, 64, 0, nullptr, nullptr, 0));
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        server.push_input_report(in_rep, sizeof(in_rep));

        UsbIpRet ret;
        assert(recv_usbip_ret(sock, ret));
        assert(ret.command == 3u && ret.seqnum == urb_seq && ret.ep == 4u && ret.status == 0);
        assert(ret.payload.size() == 64);
        assert(std::memcmp(ret.payload.data(), in_rep, 64) == 0);

        // 5b. Queue Interrupt IN URB and cancel it via USBIP_CMD_UNLINK
        uint32_t cancel_target_seq = seq++;
        uint32_t unlink_cmd_seq = seq++;
        assert(send_cmd_submit(sock, cancel_target_seq, 1u, 4u, 64, 0, nullptr, nullptr, 0));
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        assert(send_cmd_unlink(sock, unlink_cmd_seq, 1u, 4u, cancel_target_seq));

        UsbIpRet unlink_ret;
        assert(recv_usbip_ret(sock, unlink_ret));
        assert(unlink_ret.command == 4u); // USBIP_RET_UNLINK
        assert(unlink_ret.seqnum == unlink_cmd_seq);
        assert(unlink_ret.status == -104); // -ECONNRESET

        // 5c. Verify push before Interrupt IN URB completes immediately without stale unlinked URB
        in_rep[7] = 99;
        server.push_input_report(in_rep, sizeof(in_rep));
        uint32_t next_in_seq = seq++;
        assert(send_cmd_submit(sock, next_in_seq, 1u, 4u, 64, 0, nullptr, nullptr, 0));
        UsbIpRet ret2;
        assert(recv_usbip_ret(sock, ret2));
        assert(ret2.command == 3u && ret2.seqnum == next_in_seq && ret2.payload.size() == 64);
        assert(ret2.payload[7] == 99);
    }

    // 6. Interrupt OUT ep=3 (48B DualSense 0x02 output report -> on_raw_hid_out)
    {
        GamepadFeedback fb{};
        fb.flags = GP_FB_RUMBLE | GP_FB_LIGHTBAR | GP_FB_ADAPTIVE_RIGHT;
        fb.low_freq_rumble = 0x8000u;
        fb.high_freq_rumble = 0x4000u;
        fb.led_r = 0x11;
        fb.led_g = 0x22;
        fb.led_b = 0x33;
        fb.right_trigger_effect = {0x02, 0x90, 0x01, 0xFF, 0, 0, 0, 0, 0, 0, 0};

        uint8_t usb48[48]{};
        build_dualsense_usb_output_from_feedback(fb, usb48);

        uint32_t out_seq = seq++;
        assert(send_cmd_submit(sock, out_seq, 0u, 3u, 48, 0, nullptr, usb48, sizeof(usb48)));

        UsbIpRet ret;
        assert(recv_usbip_ret(sock, ret));
        assert(ret.command == 3u && ret.seqnum == out_seq && ret.status == 0 && ret.actual_length == 48);

        std::unique_lock<std::mutex> lk(out_mu);
        assert(out_cv.wait_for(lk, std::chrono::seconds(2),
                               [&]() { return !received_hid_out.empty(); }));
        assert(received_hid_out.back().size() == 48);
        assert(std::memcmp(received_hid_out.back().data(), usb48, 48) == 0);
    }

    // 7. Isochronous OUT ep=1 (10 packets x 48 frames = 480 frames * 4ch * 2B = 3840B)
    {
        constexpr uint32_t kPkts = 10;
        constexpr uint32_t kFramesPerPkt = 48;
        constexpr uint32_t kBytesPerPkt = kFramesPerPkt * 4u * 2u; // 384
        constexpr uint32_t kTotalFrames = kPkts * kFramesPerPkt;    // 480
        constexpr uint32_t kTotalBytes = kPkts * kBytesPerPkt;      // 3840

        std::vector<int16_t> expected_pcm(kTotalFrames * 4u);
        std::vector<uint8_t> iso_payload(kTotalBytes, 0);
        for (size_t f = 0; f < kTotalFrames; ++f) {
            for (int c = 0; c < 4; ++c) {
                int16_t sample = static_cast<int16_t>((static_cast<int32_t>(f) * 17 + c * 1000) - 10000);
                expected_pcm[f * 4u + static_cast<size_t>(c)] = sample;
                detail::put_le16s(iso_payload.data() + f * 8u + static_cast<size_t>(c) * 2u, sample);
            }
        }

        std::vector<uint8_t> iso_descs(kPkts * 16u, 0);
        for (uint32_t i = 0; i < kPkts; ++i) {
            uint8_t* d = iso_descs.data() + i * 16u;
            put_be32(d + 0, i * kBytesPerPkt); // offset
            put_be32(d + 4, kBytesPerPkt);     // length
            put_be32(d + 8, 0u);               // actual_length
            put_be32(d + 12, 0u);              // status
        }

        uint32_t iso_seq = seq++;
        assert(send_cmd_submit(sock, iso_seq, 0u, 1u, static_cast<int32_t>(kTotalBytes),
                               static_cast<int32_t>(kPkts), nullptr,
                               iso_payload.data(), iso_payload.size(),
                               iso_descs.data(), iso_descs.size()));

        UsbIpRet ret;
        assert(recv_usbip_ret(sock, ret));
        assert(ret.command == 3u && ret.seqnum == iso_seq && ret.status == 0);
        assert(ret.actual_length == static_cast<int32_t>(kTotalBytes));
        assert(ret.number_of_packets == static_cast<int32_t>(kPkts));
        assert(ret.iso_descs.size() == kPkts * 16u);
        for (uint32_t i = 0; i < kPkts; ++i) {
            const uint8_t* d = ret.iso_descs.data() + i * 16u;
            assert(get_be32(d + 8) == kBytesPerPkt); // actual_length == length
            assert(get_be32s(d + 12) == 0);          // status == 0
        }

        std::unique_lock<std::mutex> lk(out_mu);
        assert(out_cv.wait_for(lk, std::chrono::seconds(2),
                               [&]() { return !received_haptic_pcm.empty(); }));
        assert(received_haptic_pcm.back().size() == expected_pcm.size());
        assert(received_haptic_pcm.back() == expected_pcm);
    }

    sock.close();
    server.stop();
    assert(!server.is_running());

    std::cout << "test_usbip_dualsense: ALL TESTS PASSED" << std::endl;
    return 0;
}
