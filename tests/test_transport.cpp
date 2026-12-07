#include "../core/audio_codec.hpp"
#include "../core/keycodes.hpp"
#include "../core/net_socket.hpp"
#include "../core/session.hpp"
#include "../core/trust_store.hpp"
#include "../core/video_transport.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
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

int main() {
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

    // Wait >3ms so maintenance triggers NACK
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::vector<NackRequest> nacks;
    bool pli = false;
    reasm.poll_maintenance(nacks, pli);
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
