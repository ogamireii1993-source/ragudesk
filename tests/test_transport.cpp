#include "../core/audio_codec.hpp"
#include "../core/keycodes.hpp"
#include "../core/mouse_input.hpp"
#include "../core/net_socket.hpp"
#include "../core/session.hpp"
#include "../core/trust_store.hpp"
#include "../core/video_transport.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <vector>

using namespace novadesk;

namespace {

void test_mouse_motion_order() {
    for (bool relative : {false, true}) {
        const auto bytes = mouse_motion_packet(42, 0.25f, 0.75f, relative);
        ByteReader r(bytes);
        const auto type = r.read_u8();
        const auto seq = r.read_u32();
        const auto flags = r.read_u8();
        const auto x = r.read_f32();
        const auto y = r.read_f32();
        assert(type == static_cast<uint8_t>(UdpMsgType::UDP_MOUSE_MOVE) && seq == 42);
        assert(flags == (relative ? kMouseFlagRelative : 0));
        assert(x == 0.25f && y == 0.75f && r.ok() && r.remaining() == 0);
    }
    MouseMotionOrder motion;
    auto check = [&](uint32_t seq, bool relative, bool expected) {
        const bool accepted = motion.accept(seq, relative);
        assert(accepted == expected);
    };
    check(UINT32_MAX - 2, false, true);
    check(0, false, true);
    check(UINT32_MAX, false, false); // Stale absolute position after wrap.
    check(0, false, false);
    check(3, true, true);
    check(1, true, true);            // Late relative deltas still count once.
    check(1, true, false);
    check(2, false, false);          // Old absolute would undo a newer delta.
    check(5, false, true);
    check(4, true, false);           // Superseded by absolute position.
    check(100, true, true);
    check(36, true, false);
    check(37, true, true);
    std::cout << "[PASS] Pointer order, relative deltas, duplicates and sequence wrap\n";
}

void test_reference_order() {
    VideoFragmenter tx;
    VideoReassembler rx;
    std::vector<ReassembledFrame> frames;
    std::vector<uint8_t> pixels(kUdpFragPayload + 13, 0x24);
    auto send = [&](const std::vector<uint8_t>& frag) {
        rx.push_fragment(frag.data(), frag.size(), frames);
    };
    auto key = tx.fragment_frame(1, kVideoFlagKeyframe, 10, pixels.data(), pixels.size());
    auto p2 = tx.fragment_frame(2, 0, 20, pixels.data(), pixels.size());
    auto p3 = tx.fragment_frame(3, 0, 30, pixels.data(), 1);
    auto p4 = tx.fragment_frame(4, 0, 40, pixels.data(), 1);
    send(key[0]);
    send(p2[0]);
    send(p3[0]); // Completes first; neither of its references is ready.
    send(p4[0]);
    assert(frames.empty());
    send(key[1]);
    assert(frames.size() == 1 && frames.front().frame_id == 1);
    auto parity = tx.generate_fec_packets(2, 0, 20, p2, 1);
    rx.push_fec_packet(parity[0].data(), parity[0].size(), frames);
    assert(frames.size() == 4 && frames[1].data == pixels);
    for (size_t i = 0; i < frames.size(); ++i) assert(frames[i].frame_id == i + 1);
    send(p2[1]);
    send(key[1]); // Late retransmits must not roll back the picture.
    assert(frames.size() == 4 && rx.fec_recovered() == 1 && rx.frames_dropped() == 0);
    std::cout << "[PASS] Reordered IDR and dependent frames drain in order after FEC repair\n";
}

void test_whole_frame_loss() {
    using namespace std::chrono_literals;
    VideoFragmenter tx;
    VideoReassembler rx;
    std::vector<ReassembledFrame> frames;
    std::vector<NackRequest> nacks;
    bool pli = false;
    std::vector<uint8_t> pixels(64 * kUdpFragPayload + 1, 0xAF);
    auto key = tx.fragment_frame(UINT32_MAX, kVideoFlagKeyframe, 10, pixels.data(), 1);
    auto lost = tx.fragment_frame(0, 0, 20, pixels.data(), pixels.size());
    auto next = tx.fragment_frame(1, 0, 30, pixels.data(), 1);
    rx.push_fragment(key[0].data(), key[0].size(), frames);
    rx.push_fragment(next[0].data(), next[0].size(), frames);
    assert(frames.size() == 1 && frames.front().frame_id == UINT32_MAX);

    // No fragment of frame zero arrived. Bootstrap a NACK without knowing
    // the original fragment count, then request the last missing fragment.
    rx.poll_maintenance(nacks, pli, std::chrono::steady_clock::now() + 5ms);
    assert(!pli && nacks.size() == 1 && nacks.front().frame_id == 0);
    auto retry = tx.get_nack_retransmits(0, nacks[0].base_idx, nacks[0].missing_mask);
    assert(retry.size() == 64 && lost.size() == 65);
    for (const auto& f : retry) rx.push_fragment(f.data(), f.size(), frames);
    rx.poll_maintenance(nacks, pli, std::chrono::steady_clock::now() + 10ms);
    assert(!pli && nacks.size() == 1 && nacks[0].base_idx == 64 && nacks[0].missing_mask == 1);
    retry = tx.get_nack_retransmits(0, nacks[0].base_idx, nacks[0].missing_mask);
    for (const auto& f : retry) rx.push_fragment(f.data(), f.size(), frames);
    assert(frames.size() == 3 && frames[1].data == pixels && frames[2].frame_id == 1);
    assert(!rx.waiting_for_idr() && rx.nacks_sent() == 2);

    tx.reset();
    auto stale = tx.get_nack_retransmits(1, 0, 1);
    assert(stale.empty());
    std::cout << "[PASS] Whole-frame repair across ID wrap, 64-packet boundary and session reset\n";
}

void test_burst_loss() {
    using namespace std::chrono_literals;
    VideoFragmenter tx;
    VideoReassembler rx;
    std::vector<ReassembledFrame> frames;
    std::vector<NackRequest> nacks;
    bool pli = false;
    auto send = [&](uint32_t id, uint8_t flags, bool lost = false) {
        const auto byte = static_cast<uint8_t>(id);
        auto packet = tx.fragment_frame(id, flags, 0, &byte, 1);
        if (!lost) rx.push_fragment(packet[0].data(), packet[0].size(), frames);
    };
    auto retry = [&](const NackRequest& req) {
        for (const auto& packet : tx.get_nack_retransmits(req.frame_id, req.base_idx, req.missing_mask))
            rx.push_fragment(packet.data(), packet.size(), frames);
    };

    // Two serial round trips at 25 ms would miss the 45 ms deadline.
    send(UINT32_MAX - 1, kVideoFlagKeyframe);
    send(UINT32_MAX, 0, true);
    send(0, 0, true);
    send(1, 0);
    const auto now = std::chrono::steady_clock::now();
    rx.poll_maintenance(nacks, pli, now + 5ms);
    assert(!pli && nacks.size() == 2 && nacks[0].frame_id == UINT32_MAX && nacks[1].frame_id == 0);
    retry(nacks.front());
    rx.poll_maintenance(nacks, pli, now + 6ms);
    assert(!pli && nacks.empty()); // First repair must not restart the second frame's timer.
    rx.poll_maintenance(nacks, pli, now + 13ms);
    assert(!pli && nacks.size() == 1 && nacks.front().frame_id == 0);
    retry(nacks.front());
    rx.poll_maintenance(nacks, pli, now + 46ms);
    assert(!pli && nacks.empty() && frames.size() == 4 && rx.frames_dropped() == 0);
    assert(frames[1].frame_id == UINT32_MAX && frames[2].frame_id == 0 && frames[3].frame_id == 1);

    // An early reply in the middle leaves two holes. Retry both, then
    // accept reverse-order replies without re-requesting a buffered frame.
    send(2, 0, true);
    send(3, 0, true);
    send(4, 0, true);
    send(5, 0);
    const auto second = std::chrono::steady_clock::now();
    rx.poll_maintenance(nacks, pli, second + 5ms);
    assert(!pli && nacks.size() == 3 && nacks[1].frame_id == 3);
    retry(nacks[1]);
    rx.poll_maintenance(nacks, pli, second + 13ms);
    assert(!pli && nacks.size() == 2 && nacks[0].frame_id == 2 && nacks[1].frame_id == 4);
    retry(nacks[1]);
    retry(nacks[0]);
    assert(frames.size() == 8 && frames.back().frame_id == 5 && !rx.waiting_for_idr());
    assert(rx.nacks_sent() == 8 && rx.frames_dropped() == 0);

    send(10000, 0);
    rx.poll_maintenance(nacks, pli, std::chrono::steady_clock::now() + 5ms);
    assert(!pli && !nacks.empty() && nacks.size() <= VideoReassembler::kMaxSlots - 1);
    std::cout << "[PASS] Bounded burst repair across ID wrap, partial retries and reverse-order replies\n";
}

void test_reference_timeout() {
    using namespace std::chrono_literals;
    VideoFragmenter tx;
    VideoReassembler rx;
    std::vector<ReassembledFrame> frames;
    std::vector<NackRequest> nacks;
    bool pli = false;
    auto send = [&](uint32_t id, uint8_t flags) {
        const uint8_t byte = static_cast<uint8_t>(id);
        auto packet = tx.fragment_frame(id, flags, 0, &byte, 1);
        rx.push_fragment(packet[0].data(), packet[0].size(), frames);
    };
    send(1, kVideoFlagKeyframe);
    send(3, 0);
    const auto now = std::chrono::steady_clock::now();
    rx.poll_maintenance(nacks, pli, now + 46ms);
    assert(pli && rx.waiting_for_idr() && frames.size() == 1 && nacks.empty());
    send(4, 0);
    send(2, 0); // Even a late repair cannot reopen a broken reference chain.
    assert(frames.size() == 1);
    rx.poll_maintenance(nacks, pli, now + 100ms);
    assert(!pli && nacks.empty());
    rx.poll_maintenance(nacks, pli, now + 350ms);
    assert(pli); // No further media needed to retry if the first PLI was lost.
    send(5, kVideoFlagKeyframe);
    send(6, 0);
    assert(!rx.waiting_for_idr() && frames.size() == 3 && frames[1].frame_id == 5);
    rx.poll_maintenance(nacks, pli, now + 700ms);
    assert(!pli && nacks.empty());

    send(7, kVideoFlagHevc);
    assert(rx.waiting_for_idr() && frames.size() == 3);
    send(8, kVideoFlagHevc | kVideoFlagKeyframe);
    send(9, kVideoFlagHevc);
    assert(!rx.waiting_for_idr() && frames.size() == 5);
    rx.reset();
    send(20, 0);
    rx.poll_maintenance(nacks, pli, std::chrono::steady_clock::now() + 5ms);
    assert(pli && frames.size() == 5);
    send(19, kVideoFlagKeyframe);
    assert(!rx.waiting_for_idr() && frames.size() == 7 && frames.back().frame_id == 20);

    // Exhaust the bounded reorder window. No dependent frame may escape,
    // and an independent picture must immediately supersede the backlog.
    for (uint32_t i = 0; i <= VideoReassembler::kMaxSlots; ++i) send(22 + i, 0);
    assert(rx.waiting_for_idr() && frames.size() == 7);
    send(40, kVideoFlagKeyframe);
    assert(!rx.waiting_for_idr() && frames.size() == 8 && frames.back().frame_id == 40);
    rx.on_decode_error();
    send(41, 0);
    rx.poll_maintenance(nacks, pli, now + 1200ms);
    assert(pli && frames.size() == 8);
    send(42, kVideoFlagKeyframe);
    assert(!rx.waiting_for_idr() && frames.size() == 9);
    std::cout << "[PASS] Lost PLI retries, decoder damage, IDR recovery, codec change, startup and reorder overflow\n";
}

void test_fragment_consistency() {
    VideoFragmenter tx;
    VideoReassembler rx;
    std::vector<ReassembledFrame> frames;
    std::vector<uint8_t> pixels(kUdpFragPayload + 5, 0xCD);
    auto frags = tx.fragment_frame(1, kVideoFlagKeyframe, 1, pixels.data(), pixels.size());
    auto fec = tx.generate_fec_packets(1, kVideoFlagKeyframe, 1, frags, 1);
    // Parity first, short last shard, corrupt metadata in the recovered header.
    auto bad = fec[0];
    bad[23 + 2] ^= 1;
    rx.push_fec_packet(bad.data(), bad.size(), frames);
    rx.push_fragment(frags[1].data(), frags[1].size(), frames);
    assert(frames.empty() && rx.fec_recovered() == 0);
    auto wrong = frags[0];
    wrong[9] ^= kVideoFlagKeyframe;
    rx.push_fragment(wrong.data(), wrong.size(), frames);
    rx.push_fragment(frags[0].data(), frags[0].size() - 1, frames);
    assert(frames.empty());
    rx.push_fragment(frags[0].data(), frags[0].size(), frames);
    assert(frames.size() == 1 && frames[0].data == pixels);

    rx.reset();
    rx.push_fec_packet(fec[0].data(), fec[0].size(), frames);
    rx.push_fragment(frags[1].data(), frags[1].size(), frames);
    assert(frames.size() == 2 && frames[1].data == pixels && rx.fec_recovered() == 1);
    std::cout << "[PASS] Parity-first FEC, invalid recovered metadata and truncated fragment rejection\n";
}

} // namespace

int main() {
    test_mouse_motion_order();
    test_reference_order();
    test_whole_frame_loss();
    test_burst_loss();
    test_reference_timeout();
    test_fragment_consistency();

    // 1. Test VideoFragmenter + VideoReassembler with simulated loss & NACK recovery
    VideoFragmenter fragger;
    VideoReassembler reasm;

    std::vector<uint8_t> frame_data(12000);
    for (size_t i = 0; i < frame_data.size(); ++i) {
        frame_data[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
    }

    auto frags = fragger.fragment_frame(42, kVideoFlagKeyframe, 12345678ULL,
                                        frame_data.data(), frame_data.size());
    assert(frags.size() == 10); // ceil(12000 / 1280)

    std::vector<ReassembledFrame> out;
    // Drop fragment 3 and 7 intentionally, deliver rest out of order
    for (int idx : {9, 8, 6, 5, 4, 2, 1, 0}) {
        reasm.push_fragment(frags[idx].data(), frags[idx].size(), out);
    }
    assert(out.empty());

    // Advance the maintenance clock without sleeping on CI.
    std::vector<NackRequest> nacks;
    bool pli = false;
    reasm.poll_maintenance(nacks, pli, std::chrono::steady_clock::now() + std::chrono::milliseconds(5));
    assert(!pli);
    assert(nacks.size() == 1);
    assert(nacks[0].frame_id == 42);

    auto retr = fragger.get_nack_retransmits(nacks[0].frame_id, nacks[0].base_idx, nacks[0].missing_mask);
    assert(retr.size() == 2);
    for (const auto& r : retr) {
        reasm.push_fragment(r.data(), r.size(), out);
    }
    assert(out.size() == 1);
    assert(out[0].frame_id == 42);
    assert(out[0].data == frame_data);
    std::cout << "[PASS] UDP VideoFragmenter/Reassembler NACK recovery (" << frags.size() << " frags)\n";

    // 2. Test IMA-ADPCM encode/decode quality
    ImaAdpcmEncoder aenc;
    ImaAdpcmDecoder adec;
    constexpr size_t kSamples = 480;
    std::vector<int16_t> pcm(kSamples * 2);
    constexpr double kPi = 3.14159265358979323846;
    for (size_t i = 0; i < kSamples; ++i) {
        double t = static_cast<double>(i) / 48000.0;
        pcm[i * 2 + 0] = static_cast<int16_t>(16000.0 * std::sin(2.0 * kPi * 440.0 * t));
        pcm[i * 2 + 1] = static_cast<int16_t>(12000.0 * std::cos(2.0 * kPi * 880.0 * t));
    }
    auto encoded = aenc.encode(pcm.data(), kSamples);
    assert(encoded.size() == 8 + kSamples);
    auto decoded = adec.decode(encoded.data(), encoded.size(), kSamples);
    assert(decoded.size() == pcm.size());

    double sig = 0.0, err = 0.0;
    for (size_t i = 0; i < pcm.size(); ++i) {
        double s = pcm[i];
        double e = pcm[i] - decoded[i];
        sig += s * s;
        err += e * e;
    }
    double snr_db = 10.0 * std::log10(sig / std::max(1.0, err));
    assert(snr_db > 25.0);
    std::cout << "[PASS] Stereo IMA-ADPCM codec SNR=" << snr_db << " dB\n";

    // 3. Test keycode roundtrips
    assert(hid_to_linux_evdev(ND_KEY_A) == 30);
    assert(hid_to_linux_evdev(ND_KEY_LCTRL) == 29);
    assert(macos_vk_to_hid(0x00) == ND_KEY_A);
    assert(hid_to_macos_vk(ND_KEY_RETURN) == 0x24);
    assert(hid_to_windows_scancode(ND_KEY_A).scan == 0x1E && !hid_to_windows_scancode(ND_KEY_A).extended);
    assert(hid_to_windows_scancode(ND_KEY_UP).scan == 0x48 && hid_to_windows_scancode(ND_KEY_UP).extended);
    assert(hid_to_windows_scancode(ND_KEY_RCTRL).scan == 0x1D && hid_to_windows_scancode(ND_KEY_RCTRL).extended);
    assert(windows_scancode_to_hid(0x1E, false) == ND_KEY_A);
    assert(windows_scancode_to_hid(0x48, true) == ND_KEY_UP);
    assert(windows_scancode_to_hid(0x1D, true) == ND_KEY_RCTRL);
    assert(windows_scancode_to_hid(0x1D, false) == ND_KEY_LCTRL);
    std::cout << "[PASS] HID <-> Linux evdev / macOS CGKeyCode / Windows scancode mappings\n";

    // 4. Test directory listing for Remote File Manager
    std::string resolved, fs_err;
    std::vector<FsEntry> entries;
    assert(list_directory_entries(".", resolved, entries, fs_err));
    assert(!resolved.empty() && !entries.empty());
    std::cout << "[PASS] list_directory_entries (" << entries.size() << " entries in " << resolved << ")\n";

    // 5. Test TrustStore persistence (host PIN, trusted clients, saved devices)
    {
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(::GetCurrentProcessId());
#else
        const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
        std::filesystem::path tmp_dir_path = std::filesystem::temp_directory_path() /
            ("novadesk_test_trust_" + std::to_string(pid));
        std::string tmp_dir = tmp_dir_path.string();
        std::filesystem::remove_all(tmp_dir_path);
        set_config_dir_override(tmp_dir);

        std::string hid1 = load_or_create_host_id();
        std::string hid2 = load_or_create_host_id();
        assert(!hid1.empty() && hid1 == hid2);

        save_host_pin("987654");
        assert(load_or_create_host_pin() == "987654");

        add_trusted_client(TrustedClient{"cli-abc", "MacBook-Neo", "tok-secret-123"});
        add_trusted_client(TrustedClient{"cli-def", "SteamDeck-OLED", "tok-secret-456"});
        assert(find_trusted_token("cli-abc") == "tok-secret-123");
        assert(find_trusted_token("cli-def") == "tok-secret-456");
        assert(list_trusted_clients().size() == 2);

        // Individual trusted client revocation preserves remaining clients
        assert(remove_trusted_client("cli-abc") == true);
        assert(remove_trusted_client("cli-missing") == false);
        assert(find_trusted_token("cli-abc").empty());
        assert(find_trusted_token("cli-def") == "tok-secret-456");
        assert(list_trusted_clients().size() == 1);

        SavedDevice sd;
        sd.host_id = hid1;
        sd.hostname = "raguos";
        sd.os_name = "linux";
        sd.ip = "192.168.1.34";
        sd.port = 47989;
        sd.token = "tok-secret-123";
        upsert_saved_device(sd);

        SavedDevice found;
        assert(find_saved_device("192.168.1.34", found));
        assert(found.token == "tok-secret-123");
        assert(list_saved_devices().size() == 1);

        remove_saved_device(hid1);
        assert(list_saved_devices().empty());
        clear_trusted_clients();
        assert(list_trusted_clients().empty());

        set_config_dir_override("");
        std::error_code rm_ec;
        std::filesystem::remove_all(tmp_dir_path, rm_ec);
        std::cout << "[PASS] TrustStore persistent pairing & device registration" << std::endl;
    }

    // 6. Test stream resolution sanitization bounds & even alignment
    {
        uint16_t w = 0, h = 0;
        sanitize_stream_resolution(w, h);
        assert(w == 0 && h == 0);

        w = 500; h = 300;
        sanitize_stream_resolution(w, h);
        assert(w == kMinStreamWidth && h == kMinStreamHeight);

        w = 5000; h = 3000;
        sanitize_stream_resolution(w, h);
        assert(w == kMaxStreamWidth && h == kMaxStreamHeight);

        w = 1921; h = 1201;
        sanitize_stream_resolution(w, h);
        assert(w == 1920 && h == 1200);

        std::cout << "[PASS] sanitize_stream_resolution bounds (640x480 .. 4096x2160 even)\n";
    }

    // 7. Test exact even-pixel CVT-RBv2 modelines (no 8px width rounding)
    {
        CvtModeline m1 = compute_cvt_rb2_modeline(1636, 1024, 60);
        assert(m1.hdisplay == 1636 && m1.vdisplay == 1024);
        assert(m1.htotal == 1716 && m1.vtotal == 1054);
        assert(m1.hdisplay < m1.hsync_start && m1.hsync_start < m1.hsync_end && m1.hsync_end < m1.htotal);
        assert(m1.vdisplay < m1.vsync_start && m1.vsync_start < m1.vsync_end && m1.vsync_end < m1.vtotal);
        assert(m1.pclk_mhz > 100.0 && m1.pclk_mhz < 120.0);

        const uint16_t cases[4][2] = {{1470, 956}, {1512, 982}, {2816, 1762}, {3840, 2160}};
        for (const auto& c : cases) {
            CvtModeline mc = compute_cvt_rb2_modeline(c[0], c[1], 60);
            assert(mc.hdisplay == c[0] && mc.vdisplay == c[1]);
            assert(mc.hdisplay < mc.hsync_start && mc.hsync_start < mc.hsync_end && mc.hsync_end < mc.htotal);
            assert(mc.vdisplay < mc.vsync_start && mc.vsync_start < mc.vsync_end && mc.vsync_end < mc.vtotal);
        }
        std::cout << "[PASS] CVT-RBv2 exact even-pixel modelines (1636x1024, 1470x956, 1512x982, 2816x1762, 3840x2160)\n";
    }

    // 8. RaguDesk 1.3 Remote ID, MAC parser, SavedDevice v1.3 + legacy 7-col TSV, BMP thumbnails
    {
        std::string rid1 = format_remote_id("abc123def456");
        std::string rid2 = format_remote_id("abc123def456");
        std::string rid_empty = format_remote_id("");
        assert(rid1 == rid2);
        assert(rid1.size() == 12);
        assert(rid1.rfind("RD-", 0) == 0 && rid1[7] == '-');
        assert(rid_empty.size() == 12 && rid_empty.rfind("RD-", 0) == 0);

        uint8_t mac[6] = {};
        assert(parse_mac_address("AA:BB:CC:DD:EE:FF", mac));
        assert(mac[0] == 0xAA && mac[1] == 0xBB && mac[2] == 0xCC &&
               mac[3] == 0xDD && mac[4] == 0xEE && mac[5] == 0xFF);
        assert(parse_mac_address("01-23-45-67-89-ab", mac));
        assert(mac[0] == 0x01 && mac[5] == 0xAB);
        assert(!parse_mac_address("ZZ:00:11:22:33:44", mac));
        assert(!parse_mac_address("12:34", mac));
        assert(!parse_mac_address("", mac));

#ifdef _WIN32
        const unsigned long pid_v13 = static_cast<unsigned long>(::GetCurrentProcessId());
#else
        const unsigned long pid_v13 = static_cast<unsigned long>(::getpid());
#endif
        std::filesystem::path tmp_cfg = std::filesystem::temp_directory_path() /
            ("novadesk_test_v13_" + std::to_string(pid_v13));
        std::filesystem::remove_all(tmp_cfg);
        std::filesystem::create_directories(tmp_cfg);
        set_config_dir_override(tmp_cfg.string());

        // Legacy 7-column saved_devices.conf backward compatibility
        {
            std::ofstream ofs(tmp_cfg / "saved_devices.conf", std::ios::trunc);
            ofs << "legacy-host-1\tLegacyBox\tLinux\t192.168.1.50\t47989\t1700000000\tdeadbeef00\n";
        }
        auto legacy_list = list_saved_devices();
        assert(legacy_list.size() == 1);
        assert(legacy_list[0].host_id == "legacy-host-1");
        assert(legacy_list[0].port == 47989);
        assert(legacy_list[0].token == "deadbeef00");
        assert(legacy_list[0].route_mode == "lan");

        // Extended 12-column round-trip
        SavedDevice d;
        d.host_id = "__test_v13_device__";
        d.hostname = "RaguWorkstation";
        d.os_name = "Linux";
        d.ip = "192.168.1.77";
        d.token = "tok123456";
        d.port = 47989;
        d.last_connected = 1796500000ULL;
        d.mac_address = "10:20:30:40:50:60";
        d.encoder = "VAAPI HEVC";
        d.width = 2560;
        d.height = 1440;
        d.route_mode = "lan";
        upsert_saved_device(d);

        SavedDevice loaded;
        assert(find_saved_device("__test_v13_device__", loaded));
        assert(loaded.mac_address == "10:20:30:40:50:60");
        assert(loaded.encoder == "VAAPI HEVC");
        assert(loaded.width == 2560 && loaded.height == 1440);
        assert(loaded.route_mode == "lan");
        remove_saved_device("__test_v13_device__");
        assert(!find_saved_device("__test_v13_device__", loaded));

        // 320x180 24-bit BMP thumbnail generation
        std::vector<uint8_t> bgra(16 * 16 * 4, 0x7F);
        assert(save_device_thumbnail_bmp("__test_v13_thumb__", bgra.data(), 16, 16, 16 * 4, 320, 180));
        assert(has_device_thumbnail("__test_v13_thumb__"));
        std::string tp = device_thumbnail_path("__test_v13_thumb__");
        std::ifstream tif(tp, std::ios::binary | std::ios::ate);
        assert(tif.good());
        auto sz = tif.tellg();
        assert(sz == 54 + 320 * 180 * 3);
        tif.seekg(0);
        char magic[2] = {};
        tif.read(magic, 2);
        assert(magic[0] == 'B' && magic[1] == 'M');
        tif.close();

        set_config_dir_override("");
        std::error_code rm_ec;
        std::filesystem::remove_all(tmp_cfg, rm_ec);

        std::cout << "[PASS] v1.3 Remote ID, MAC parser, SavedDevice round-trip + legacy 7-col TSV, 320x180 BMP thumbnail" << std::endl;
    }

    std::cout << "ALL TRANSPORT TESTS PASSED\n";
    return 0;
}
