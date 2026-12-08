#ifdef NDEBUG
#undef NDEBUG
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "../platform/windows/win_dxgi_capture.hpp"
#include "../platform/windows/win_gamepad_host.hpp"
#include "../platform/windows/win_input.hpp"
#include "../platform/windows/win_mf_decoder.hpp"
#include "../platform/windows/win_mf_encoder.hpp"
#include "../platform/windows/win_wasapi_audio.hpp"

#include <windows.h>
#include <objbase.h>

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace novadesk;

namespace {

void test_win_dxgi_and_vdd() {
    WinDxgiCapture cap;
    auto disps = cap.list_displays();
    auto vdd = WinDxgiCapture::query_vdd_status();
    std::cout << "[INFO] WinDxgiCapture displays=" << disps.size()
              << " vdd_detected=" << (vdd.detected ? "yes" : "no");
    if (vdd.detected) {
        std::cout << " driver=\"" << vdd.driver_name << "\" idx=" << vdd.display_index;
    }
    std::cout << "\n";
    if (!disps.empty()) {
        assert(cap.select_display(0));
    }
    cap.end_session();
    std::cout << "[PASS] WinDxgiCapture + Virtual Display Driver query lifecycle\n";
}

void test_win_mf_probe_and_roundtrip() {
    auto encs = probe_win_mf_encoders();
    std::string vk_info;
    bool vk_ok = probe_win_vulkan_runtime(vk_info);
    std::cout << "[INFO] MF encoders found=" << encs.size()
              << " | Vulkan=" << (vk_ok ? "yes" : "no") << " (" << vk_info << ")\n";

    bool has_h264_enc = false;
    for (const auto& e : encs) {
        if (e.codec == VideoCodec::H264 && e.ready) {
            has_h264_enc = true;
            break;
        }
    }

    if (!has_h264_enc) {
        std::cout << "[SKIP] No ready Media Foundation H.264 encoder MFT on this runner; skipping MF roundtrip\n";
        return;
    }

    constexpr uint32_t kW = 640;
    constexpr uint32_t kH = 360;
    WinMfEncoder enc;
    VideoEncodeConfig cfg{};
    cfg.width = kW;
    cfg.height = kH;
    cfg.fps = 30;
    cfg.bitrate_kbps = 2000;
    cfg.codec = VideoCodec::H264;
    cfg.rc_mode = RateControlMode::CBR;
    cfg.prefer_hw = false; // Deterministic SW MFT on headless CI runners
    assert(enc.init(cfg));

    WinMfDecoder dec;
    assert(dec.init(VideoCodec::H264));

    std::vector<uint8_t> bgra(static_cast<size_t>(kW) * kH * 4u, 0);
    int encoded_cnt = 0;
    int keyframe_cnt = 0;
    int decoded_cnt = 0;

    for (int f = 0; f < 8; ++f) {
        if (f == 4) {
            (void)enc.set_bitrate(4000);
        }
        for (uint32_t y = 0; y < kH; ++y) {
            for (uint32_t x = 0; x < kW; ++x) {
                size_t off = (static_cast<size_t>(y) * kW + x) * 4u;
                bgra[off + 0] = static_cast<uint8_t>((x + f * 17) & 0xFFu);
                bgra[off + 1] = static_cast<uint8_t>((y + f * 9) & 0xFFu);
                bgra[off + 2] = static_cast<uint8_t>(((x ^ y) + f * 5) & 0xFFu);
                bgra[off + 3] = 255u;
            }
        }

        CapturedFrame cf{};
        cf.width = kW;
        cf.height = kH;
        cf.stride = kW * 4u;
        cf.capture_ts_us = static_cast<uint64_t>(f) * 33333ULL;
        cf.bgra_data = bgra.data();

        EncodedPacket pkt{};
        if (enc.encode(cf, pkt) && !pkt.data.empty()) {
            ++encoded_cnt;
            if (pkt.is_keyframe) ++keyframe_cnt;
            DecodedFrame df{};
            if (dec.decode(pkt.data.data(), pkt.data.size(), df) && df.width > 0) {
                ++decoded_cnt;
            }
        }
    }

    assert(encoded_cnt >= 1);
    assert(keyframe_cnt >= 1);
    assert(decoded_cnt >= 1);
    std::cout << "[PASS] Media Foundation H.264 encode/decode roundtrip (enc=" << encoded_cnt
              << ", key=" << keyframe_cnt << ", dec=" << decoded_cnt << ", name=" << enc.name() << ")\n";
}

void test_win_wasapi_and_dualsense() {
    WinWasapiCapture cap;
    bool cap_ok = cap.init(48000, 2);
    cap.close();

    WinWasapiPlayback pb;
    bool pb_ok = pb.init(48000, 2);
    pb.close();

    WinDualSenseHapticAudio ds;
    bool ds_ok = ds.open("");
    std::string ds_name = ds.device_name();
    ds.close();

    std::cout << "[PASS] WASAPI & DualSense 4ch audio probe (cap=" << (cap_ok ? "ok" : "none")
              << ", play=" << (pb_ok ? "ok" : "none")
              << ", dualsense=" << (ds_ok ? ds_name : "not-attached") << ")\n";
}

void test_win_gamepad_drivers_and_input() {
    auto drv = WinGamepadHost::query_driver_status();
    WinInputInjector inj;
    inj.set_display_bounds(0, 0, 1920, 1080);
    inj.release_all();
    std::cout << "[PASS] Gamepad drivers (usbip-win2=" << (drv.usbip_win2_installed ? "yes" : "no")
              << ", vigem=" << (drv.vigem_installed ? "yes" : "no") << ") + WinInputInjector\n";
}

} // namespace

int main() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool com_init = SUCCEEDED(hr);

    test_win_dxgi_and_vdd();
    test_win_mf_probe_and_roundtrip();
    test_win_wasapi_and_dualsense();
    test_win_gamepad_drivers_and_input();

    if (com_init) CoUninitialize();
    std::cout << "ALL WINDOWS SMOKE TESTS PASSED\n";
    return 0;
}
