#include "../core/audio_codec.hpp"
#include "../core/keycodes.hpp"
#include "../core/session.hpp"
#include "../core/trust_store.hpp"
#include "../core/video_transport.hpp"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>
#include <unistd.h>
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
    for (size_t i = 0; i < kSamples; ++i) {
        double t = static_cast<double>(i) / 48000.0;
        pcm[i * 2 + 0] = static_cast<int16_t>(16000.0 * std::sin(2.0 * M_PI * 440.0 * t));
        pcm[i * 2 + 1] = static_cast<int16_t>(12000.0 * std::cos(2.0 * M_PI * 880.0 * t));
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
    std::cout << "[PASS] HID <-> Linux evdev / macOS CGKeyCode mappings\n";

    // 4. Test directory listing for Remote File Manager
    std::string resolved, fs_err;
    std::vector<FsEntry> entries;
    assert(list_directory_entries(".", resolved, entries, fs_err));
    assert(!resolved.empty() && !entries.empty());
    std::cout << "[PASS] list_directory_entries (" << entries.size() << " entries in " << resolved << ")\n";

    // 5. Test TrustStore persistence (host PIN, trusted clients, saved devices)
    {
        std::string tmp_dir = "/tmp/novadesk_test_trust_" + std::to_string(static_cast<unsigned long>(::getpid()));
        std::filesystem::remove_all(tmp_dir);
        set_config_dir_override(tmp_dir);

        std::string hid1 = load_or_create_host_id();
        std::string hid2 = load_or_create_host_id();
        assert(!hid1.empty() && hid1 == hid2);

        save_host_pin("987654");
        assert(load_or_create_host_pin() == "987654");

        add_trusted_client(TrustedClient{"cli-abc", "MacBook-Neo", "tok-secret-123"});
        assert(find_trusted_token("cli-abc") == "tok-secret-123");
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
        std::filesystem::remove_all(tmp_dir);
        std::cout << "[PASS] TrustStore persistent pairing & device registration\n";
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

    std::cout << "ALL TRANSPORT TESTS PASSED\n";
    return 0;
}
