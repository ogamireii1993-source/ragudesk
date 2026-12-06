#pragma once

#include "../../core/dualsense_hid.hpp"
#include "../../core/gamepad_protocol.hpp"
#include "../../core/net_socket.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace novadesk {

// Portable virtual USB/IP v1.1.1 composite Sony DualSense (054C:0CE6) server.
// Exposes 4 USB interfaces over TCP (127.0.0.1):
//   IF 0: UAC1 AudioControl
//   IF 1: UAC1 AudioStreaming OUT (Isoch ep 0x01, 48kHz 4ch 16-bit haptics/speaker)
//   IF 2: UAC1 AudioStreaming IN  (Isoch ep 0x82, 48kHz 1ch 16-bit mic silence)
//   IF 3: HID DualSense           (Int IN ep 0x84 64B, Int OUT ep 0x03 64B, 273B desc)
//
// Strictly portable C++20: depends only on core/net_socket.hpp, core/dualsense_hid.hpp,
// core/gamepad_protocol.hpp, and the C++ standard library.
class WinUsbIpDualSenseServer {
public:
    WinUsbIpDualSenseServer();
    ~WinUsbIpDualSenseServer();

    WinUsbIpDualSenseServer(const WinUsbIpDualSenseServer&) = delete;
    WinUsbIpDualSenseServer& operator=(const WinUsbIpDualSenseServer&) = delete;

    bool start(uint16_t listen_port = 0, const std::string& busid = "1-1");
    void stop();

    bool is_running() const;
    uint16_t port() const;
    std::string busid() const;

    // Parses optional "RGF1" TLV bundle for authentic DualSense feature reports (0x05/0x09/0x20, etc.).
    void set_feature_bundle(const std::vector<uint8_t>& tlv_bundle);

    // Feeds a 64-byte DualSense USB 0x01 input report to any pending or future Interrupt IN URB (ep 0x84).
    void push_input_report(const uint8_t* usb64, size_t len);

    std::function<void(const uint8_t* usb48, size_t len)> on_raw_hid_out;
    std::function<void(const int16_t* pcm_4ch, size_t frames)> on_haptic_audio_4ch;
    std::function<void(const std::string&)> on_log;

private:
    struct PendingUrb {
        uint32_t seqnum = 0;
        uint32_t devid = 0;
        uint32_t length = 0;
    };

    struct ClientSession {
        TcpSocket sock;
        std::atomic<bool> alive{true};
        std::mutex send_mu;
        std::mutex queue_mu;
        std::deque<PendingUrb> pending_int_in;
        std::deque<std::vector<uint8_t>> input_queue;
        std::vector<int16_t> haptic_accum;
    };

    void log(const std::string& msg) const;
    void accept_loop();
    void handle_connection(TcpSocket sock, std::shared_ptr<ClientSession> holder);
    void urb_loop(const std::shared_ptr<ClientSession>& session);

    bool handle_control_urb(const std::shared_ptr<ClientSession>& session,
                            uint32_t seqnum,
                            uint32_t devid,
                            uint32_t direction,
                            int32_t transfer_len,
                            const uint8_t setup[8],
                            const std::vector<uint8_t>& out_payload);

    void handle_interrupt_in(const std::shared_ptr<ClientSession>& session,
                             uint32_t seqnum,
                             uint32_t devid,
                             uint32_t transfer_len);

    void handle_interrupt_out(const std::shared_ptr<ClientSession>& session,
                              uint32_t seqnum,
                              uint32_t devid,
                              const std::vector<uint8_t>& out_payload);

    void handle_iso_out(const std::shared_ptr<ClientSession>& session,
                        uint32_t seqnum,
                        uint32_t devid,
                        int32_t start_frame,
                        const std::vector<uint8_t>& out_payload,
                        const uint8_t* iso_desc_bytes,
                        uint32_t num_packets);

    void handle_iso_in(const std::shared_ptr<ClientSession>& session,
                       uint32_t seqnum,
                       uint32_t devid,
                       int32_t start_frame,
                       int32_t transfer_len,
                       const uint8_t* iso_desc_bytes,
                       uint32_t num_packets);

    void handle_unlink(const std::shared_ptr<ClientSession>& session,
                       uint32_t cmd_seqnum,
                       uint32_t devid,
                       uint32_t direction,
                       uint32_t ep,
                       uint32_t target_seqnum);

    bool send_devlist_reply(TcpSocket& sock);
    bool send_import_reply(TcpSocket& sock, uint32_t status);
    bool send_ret_submit(ClientSession& session,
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
                         const uint8_t* iso_descs = nullptr,
                         size_t iso_descs_len = 0);
    bool send_ret_unlink(ClientSession& session,
                         uint32_t seqnum,
                         uint32_t devid,
                         uint32_t direction,
                         uint32_t ep,
                         int32_t status);

    std::vector<uint8_t> get_feature_report(uint8_t report_id, uint16_t wLength) const;
    void reap_finished_threads();

    std::atomic<bool> running_{false};
    std::atomic<uint16_t> bound_port_{0};
    TcpListener listener_;
    std::thread accept_thread_;

    mutable std::mutex cfg_mu_;
    std::string busid_ = "1-1";
    uint8_t calib_05_[kDualSenseCalib05Size]{};
    uint8_t pair_09_[kDualSensePairing09Size]{};
    uint8_t fw_20_[kDualSenseFirmware20Size]{};
    std::unordered_map<uint8_t, std::vector<uint8_t>> extra_features_;
    uint8_t last_input_[kDualSenseUsbInputSize]{};
    uint8_t active_config_ = 1;
    uint8_t alt_settings_[4]{};

    mutable std::mutex session_mu_;
    std::shared_ptr<ClientSession> active_session_;
    std::vector<std::shared_ptr<ClientSession>> open_conns_;
    std::vector<std::thread> conn_threads_;
};

} // namespace novadesk
