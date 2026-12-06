#include "../core/session.hpp"
#include "../platform/linux/ffmpeg_decoder.hpp"
#include "../platform/linux/ffmpeg_encoder.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace novadesk;

namespace {

std::vector<uint8_t> make_test_bgra(uint32_t w, uint32_t h, uint32_t frame_idx) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* row = buf.data() + static_cast<size_t>(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x) {
            row[x * 4 + 0] = static_cast<uint8_t>((x + frame_idx * 3) & 0xFF);
            row[x * 4 + 1] = static_cast<uint8_t>((y + frame_idx * 5) & 0xFF);
            row[x * 4 + 2] = static_cast<uint8_t>(((x ^ y) + frame_idx * 7) & 0xFF);
            row[x * 4 + 3] = 0xFF;
        }
    }
    return buf;
}

int run_bench() {
    constexpr uint32_t kW = 1920;
    constexpr uint32_t kH = 1080;
    constexpr uint32_t kFps = 60;
    constexpr int kFrames = 120;

    auto frame_bgra = make_test_bgra(kW, kH, 1);

    for (VideoCodec codec : {VideoCodec::H264, VideoCodec::HEVC}) {
        FFmpegVideoEncoder enc;
        bool ok = enc.init(kW, kH, kFps, 20000, codec, true);
        assert(ok);
        FFmpegVideoDecoder dec;
        assert(dec.init(enc.codec()));

        double sum_enc_us = 0.0;
        size_t total_bytes = 0;
        int decoded = 0;

        auto t_start = std::chrono::steady_clock::now();
        for (int i = 0; i < kFrames; ++i) {
            CapturedFrame cf{};
            cf.width = kW;
            cf.height = kH;
            cf.stride = kW * 4;
            cf.capture_ts_us = steady_now_us();
            cf.bgra_data = frame_bgra.data();

            EncodedPacket pkt;
            auto e0 = std::chrono::steady_clock::now();
            assert(enc.encode(cf, pkt));
            auto e1 = std::chrono::steady_clock::now();
            sum_enc_us += std::chrono::duration<double, std::micro>(e1 - e0).count();
            total_bytes += pkt.data.size();

            DecodedFrame df;
            if (dec.decode(pkt.data.data(), pkt.data.size(), df)) {
                ++decoded;
            }
        }
        double total_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
        std::cout << "[BENCH " << (codec == VideoCodec::HEVC ? "HEVC" : "H264") << "] "
                  << "encoder=" << enc.name()
                  << " active_codec=" << (enc.codec() == VideoCodec::HEVC ? "HEVC" : "H264")
                  << " res=" << kW << "x" << kH
                  << " decoded=" << decoded << "/" << kFrames
                  << " avg_enc=" << (sum_enc_us / kFrames / 1000.0) << "ms"
                  << " eff_fps=" << (kFrames / total_s)
                  << " mbps=" << (total_bytes * 8.0 / total_s / 1e6) << "\n";
        assert(decoded >= kFrames - 4);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--bench") {
            return run_bench();
        }
    }

    // 1. Enumerate VAAPI render nodes safely
    auto nodes = enumerate_vaapi_render_nodes();
    assert(!nodes.empty());
    std::cout << "[PASS] enumerate_vaapi_render_nodes returned " << nodes.size() << " candidate(s)\n";

    // 2. Probe all Linux encoders cleanly without crashing
    auto probes = probe_linux_encoders(1280, 720, 60);
    bool any_h264_ready = false;
    for (const auto& p : probes) {
        std::cout << "  [PROBE] " << p.name
                  << (p.is_hardware ? " [HW]" : " [SW]")
                  << " compiled=" << (p.compiled_in_ffmpeg ? "yes" : "no")
                  << " init_ok=" << (p.init_ok ? "yes" : "no")
                  << " (" << p.detail << ")\n";
        if (p.codec == VideoCodec::H264 && p.init_ok) {
            any_h264_ready = true;
        }
    }
    assert(any_h264_ready);
    std::cout << "[PASS] At least one H.264 encoder is ready on this machine\n";

    // 3. Verify auto-cascade H.264 & HEVC encode -> decode roundtrip (even with bogus VAAPI node)
    ::setenv("RAGUDESK_VAAPI_DEVICE", "/dev/dri/nonexistent_render_node", 1);
    for (bool prefer_hw : {false, true}) {
        FFmpegVideoEncoder enc;
        assert(enc.init(1280, 720, 60, 8000, VideoCodec::H264, prefer_hw));
        if (!prefer_hw) {
            assert(enc.name() == "libx264" || enc.name() == "libopenh264");
        }
        FFmpegVideoDecoder dec;
        assert(dec.init(enc.codec()));

        int decoded = 0;
        for (uint32_t f = 0; f < 5; ++f) {
            auto bgra = make_test_bgra(1280, 720, f);
            CapturedFrame cf{};
            cf.width = 1280;
            cf.height = 720;
            cf.stride = 1280 * 4;
            cf.capture_ts_us = steady_now_us();
            cf.bgra_data = bgra.data();

            EncodedPacket epkt;
            assert(enc.encode(cf, epkt));
            assert(!epkt.data.empty());
            if (f == 0) assert(epkt.is_keyframe);

            DecodedFrame df;
            if (dec.decode(epkt.data.data(), epkt.data.size(), df)) {
                assert(df.width == 1280 && df.height == 720);
                ++decoded;
            }
        }
        assert(decoded >= 3);
        std::cout << "[PASS] Cascade prefer_hw=" << prefer_hw
                  << " picked=" << enc.name() << " decoded=" << decoded << "/5 frames\n";
    }
    ::unsetenv("RAGUDESK_VAAPI_DEVICE");

    // 4. Verify HEVC cascade always initializes cleanly (HEVC HW or H264 SW fallback)
    {
        FFmpegVideoEncoder enc;
        assert(enc.init(1280, 720, 60, 8000, VideoCodec::HEVC, true));
        FFmpegVideoDecoder dec;
        assert(dec.init(enc.codec()));
        auto bgra = make_test_bgra(1280, 720, 0);
        CapturedFrame cf{1280, 720, 1280 * 4, steady_now_us(), bgra.data()};
        EncodedPacket epkt;
        assert(enc.encode(cf, epkt) && !epkt.data.empty());
        DecodedFrame df;
        assert(dec.decode(epkt.data.data(), epkt.data.size(), df));
        std::cout << "[PASS] HEVC cascade picked=" << enc.name()
                  << " (" << (enc.codec() == VideoCodec::HEVC ? "HEVC" : "H264 fallback") << ")\n";
    }

    return 0;
}
