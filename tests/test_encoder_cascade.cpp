#include "../core/session.hpp"
#include "../platform/linux/ffmpeg_decoder.hpp"
#include "../platform/linux/ffmpeg_encoder.hpp"
#include "../platform/linux/vulkan_dmabuf.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <unistd.h>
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
        for (const char* backend : {"vulkan", "vaapi"}) {
            ::setenv("RAGUDESK_ENCODER", backend, 1);
            ::setenv("RAGUDESK_ENCODER_STRICT", "1", 1);
            FFmpegVideoEncoder enc;
            if (!enc.init(kW, kH, kFps, 20000, codec, true)) {
                std::cout << "[SKIP BENCH " << backend << " "
                          << (codec == VideoCodec::HEVC ? "HEVC" : "H264") << "] unavailable\n";
                continue;
            }
            FFmpegVideoDecoder dec;
            DecoderBackendPref dpref = (std::string(backend) == "vulkan")
                                           ? DecoderBackendPref::VULKAN
                                           : DecoderBackendPref::VAAPI;
            assert(dec.init(enc.codec(), dpref));

            double sum_enc_us = 0.0;
            double sum_dec_us = 0.0;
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
                auto d0 = std::chrono::steady_clock::now();
                bool dok = dec.decode(pkt.data.data(), pkt.data.size(), df);
                auto d1 = std::chrono::steady_clock::now();
                if (dok) {
                    sum_dec_us += std::chrono::duration<double, std::micro>(d1 - d0).count();
                    ++decoded;
                }
            }
            double total_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
            std::cout << "[BENCH " << backend << " " << (codec == VideoCodec::HEVC ? "HEVC" : "H264") << "] "
                      << "enc=" << enc.name()
                      << " dec=" << dec.name()
                      << " res=" << kW << "x" << kH
                      << " decoded=" << decoded << "/" << kFrames
                      << " avg_enc=" << (sum_enc_us / kFrames / 1000.0) << "ms"
                      << " avg_dec=" << (decoded > 0 ? (sum_dec_us / decoded / 1000.0) : 0.0) << "ms"
                      << " eff_fps=" << (kFrames / total_s)
                      << " mbps=" << (total_bytes * 8.0 / total_s / 1e6) << "\n";
            assert(decoded >= kFrames - 4);
        }
    }
    ::unsetenv("RAGUDESK_ENCODER");
    ::unsetenv("RAGUDESK_ENCODER_STRICT");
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

    // 5. Verify Vulkan Video hardware encode -> decode + live set_bitrate + 4:4:4 roundtrip when available
    VulkanGpuProbe vk = probe_vulkan_gpu();
    std::cout << "[INFO] Vulkan probe: available=" << (vk.vulkan_available ? "yes" : "no")
              << " dev=" << (vk.device_name.empty() ? "none" : vk.device_name)
              << " idx=" << vk.hw_device_index << "\n";
    if (vk.vulkan_available && vk.hw_device_index >= 0 && vk.has_encode_h264) {
        for (VideoCodec vc : {VideoCodec::H264, VideoCodec::HEVC}) {
            if (vc == VideoCodec::HEVC && !vk.has_encode_hevc) continue;
            VideoEncodeConfig ecfg{};
            ecfg.width = 1280;
            ecfg.height = 720;
            ecfg.fps = 60;
            ecfg.bitrate_kbps = 15000;
            ecfg.codec = vc;
            ecfg.backend_pref = EncoderBackendPref::VULKAN;
            ecfg.rc_mode = RateControlMode::CBR;

            FFmpegVideoEncoder venc;
            assert(venc.init(ecfg));
            assert(venc.name() == (vc == VideoCodec::HEVC ? "hevc_vulkan" : "h264_vulkan"));

            FFmpegVideoDecoder vdec;
            assert(vdec.init(venc.codec(), DecoderBackendPref::VULKAN));
            assert(vdec.name().find("vulkan") != std::string::npos);

            int dec_ok = 0;
            for (int f = 0; f < 6; ++f) {
                if (f == 3) assert(venc.set_bitrate(25000));
                auto bgra = make_test_bgra(1280, 720, static_cast<uint32_t>(f));
                CapturedFrame cf{1280, 720, 1280 * 4, steady_now_us(), bgra.data()};
                EncodedPacket pkt;
                assert(venc.encode(cf, pkt) && !pkt.data.empty());
                DecodedFrame df;
                if (vdec.decode(pkt.data.data(), pkt.data.size(), df)) {
                    assert(df.width == 1280 && df.height == 720);
                    ++dec_ok;
                }
            }
            assert(dec_ok >= 4);
            std::cout << "[PASS] Vulkan Video roundtrip: " << venc.name()
                      << " -> " << vdec.name() << " decoded=" << dec_ok << "/6\n";
        }
    }

    // 6. Verify 4:4:4 chroma AUTO routing roundtrip (true YUV444 HW or libx264 High 4:4:4 -> AUTO decoder)
    {
        VideoEncodeConfig c444{};
        c444.width = 1280;
        c444.height = 720;
        c444.fps = 60;
        c444.bitrate_kbps = 20000;
        c444.codec = VideoCodec::H264;
        c444.chroma = ChromaFormat::YUV444;
        FFmpegVideoEncoder enc;
        assert(enc.init(c444));
        FFmpegVideoDecoder dec;
        assert(dec.init(enc.codec(), DecoderBackendPref::AUTO));
        int dec_cnt = 0;
        int dec_444 = 0;
        for (int f = 0; f < 6; ++f) {
            auto bgra = make_test_bgra(1280, 720, static_cast<uint32_t>(11 + f));
            CapturedFrame cf{1280, 720, 1280 * 4, steady_now_us(), bgra.data()};
            EncodedPacket pkt;
            assert(enc.encode(cf, pkt) && !pkt.data.empty());
            assert(pkt.chroma == ChromaFormat::YUV444);
            DecodedFrame df;
            if (dec.decode(pkt.data.data(), pkt.data.size(), df)) {
                assert(df.width == 1280 && df.height == 720);
                ++dec_cnt;
                if (df.chroma == ChromaFormat::YUV444) ++dec_444;
            }
        }
        assert(dec_cnt == 6);
        assert(dec_444 == 6);
        std::cout << "[PASS] 4:4:4 AUTO encode/decode roundtrip enc=" << enc.name()
                  << " dec=" << dec.name() << " decoded=" << dec_cnt << "/6 dec_444=" << dec_444 << "\n";
    }

    // 7. Verify AV1 Vulkan Video hardware decode when supported (real silicon AV1 OBU decode)
    if (vk.vulkan_available && vk.hw_device_index >= 0 && vk.has_decode_av1) {
        const AVCodec* av1_enc = nullptr;
        if (!vk.has_encode_av1) {
            av1_enc = avcodec_find_encoder_by_name("libsvtav1");
        }
        std::vector<std::vector<uint8_t>> obus;
        if (vk.has_encode_av1) {
            VideoEncodeConfig acfg{};
            acfg.width = 1280;
            acfg.height = 720;
            acfg.fps = 60;
            acfg.bitrate_kbps = 8000;
            acfg.codec = VideoCodec::AV1;
            acfg.backend_pref = EncoderBackendPref::VULKAN;
            FFmpegVideoEncoder enc;
            if (enc.init(acfg) && enc.codec() == VideoCodec::AV1) {
                for (int f = 0; f < 6; ++f) {
                    auto bgra = make_test_bgra(1280, 720, static_cast<uint32_t>(f + 20));
                    CapturedFrame cf{1280, 720, 1280 * 4, steady_now_us(), bgra.data()};
                    EncodedPacket pkt;
                    if (enc.encode(cf, pkt) && !pkt.data.empty()) obus.push_back(std::move(pkt.data));
                }
            }
        } else if (av1_enc) {
            AVCodecContext* sctx = avcodec_alloc_context3(av1_enc);
            assert(sctx != nullptr);
            sctx->width = 1280;
            sctx->height = 720;
            sctx->time_base = AVRational{1, 60};
            sctx->framerate = AVRational{60, 1};
            sctx->pix_fmt = AV_PIX_FMT_YUV420P;
            sctx->bit_rate = 6000000;
            av_opt_set_int(sctx->priv_data, "preset", 12, 0);
            if (avcodec_open2(sctx, av1_enc, nullptr) == 0) {
                AVFrame* fr = av_frame_alloc();
                AVPacket* pk = av_packet_alloc();
                fr->format = AV_PIX_FMT_YUV420P;
                fr->width = 1280;
                fr->height = 720;
                assert(av_frame_get_buffer(fr, 32) >= 0);
                for (int f = 0; f <= 6; ++f) {
                    if (f < 6) {
                        assert(av_frame_make_writable(fr) >= 0);
                        for (int y = 0; y < 720; ++y) {
                            std::memset(fr->data[0] + y * fr->linesize[0], (f * 30 + y) & 0xFF, 1280);
                        }
                        for (int y = 0; y < 360; ++y) {
                            std::memset(fr->data[1] + y * fr->linesize[1], 128, 640);
                            std::memset(fr->data[2] + y * fr->linesize[2], 128, 640);
                        }
                        fr->pts = f;
                        assert(avcodec_send_frame(sctx, fr) >= 0);
                    } else {
                        avcodec_send_frame(sctx, nullptr);
                    }
                    while (true) {
                        av_packet_unref(pk);
                        int r = avcodec_receive_packet(sctx, pk);
                        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF || r < 0) break;
                        obus.emplace_back(pk->data, pk->data + pk->size);
                    }
                }
                av_packet_free(&pk);
                av_frame_free(&fr);
            }
            avcodec_free_context(&sctx);
        }

        if (!obus.empty()) {
            FFmpegVideoDecoder av1_dec;
            assert(av1_dec.init(VideoCodec::AV1, DecoderBackendPref::VULKAN));
            assert(av1_dec.name() == "av1-vulkan-hw");
            int dec_ok = 0;
            for (const auto& obu : obus) {
                DecodedFrame df;
                if (av1_dec.decode(obu.data(), obu.size(), df)) {
                    assert(df.width == 1280 && df.height == 720);
                    assert(df.is_hw_vulkan);
                    ++dec_ok;
                }
            }
            assert(dec_ok >= static_cast<int>(obus.size()) - 1);
            std::cout << "[PASS] AV1 Vulkan Video HW decode verified (" << av1_dec.name()
                      << " decoded=" << dec_ok << "/" << obus.size() << ")\n";
        } else {
            std::cout << "[SKIP] No AV1 generator encoder available for AV1 Vulkan decode test\n";
        }
    }

    // 8. Verify 10-bit HDR (P010) HEVC Vulkan Video roundtrip
    if (vk.vulkan_available && vk.hw_device_index >= 0 && vk.has_encode_hevc && vk.has_decode_hevc) {
        VideoEncodeConfig hcfg{};
        hcfg.width = 1280;
        hcfg.height = 720;
        hcfg.fps = 60;
        hcfg.bitrate_kbps = 15000;
        hcfg.codec = VideoCodec::HEVC;
        hcfg.color_depth = ColorDepth::BIT10_HDR;
        hcfg.backend_pref = EncoderBackendPref::VULKAN;
        FFmpegVideoEncoder enc;
        assert(enc.init(hcfg));
        assert(enc.name() == "hevc_vulkan");

        FFmpegVideoDecoder dec;
        assert(dec.init(VideoCodec::HEVC, DecoderBackendPref::VULKAN));
        int dec_ok = 0;
        int dec_10bit = 0;
        for (int f = 0; f < 6; ++f) {
            auto bgra = make_test_bgra(1280, 720, static_cast<uint32_t>(30 + f));
            CapturedFrame cf{1280, 720, 1280 * 4, steady_now_us(), bgra.data()};
            EncodedPacket pkt;
            assert(enc.encode(cf, pkt) && !pkt.data.empty());
            assert(pkt.color_depth == ColorDepth::BIT10_HDR);
            DecodedFrame df;
            if (dec.decode(pkt.data.data(), pkt.data.size(), df)) {
                assert(df.width == 1280 && df.height == 720);
                ++dec_ok;
                if (df.color_depth == ColorDepth::BIT10_HDR) ++dec_10bit;
            }
        }
        assert(dec_ok == 6 && dec_10bit == 6);
        std::cout << "[PASS] HDR 10-bit (P010) Vulkan Video roundtrip: " << enc.name()
                  << " -> " << dec.name() << " decoded=" << dec_ok << "/6 dec_10bit=" << dec_10bit << "/6\n";
    }

    // 9. Verify real live ABR set_bitrate() drops output bitrate on Vulkan Video encoders
    if (vk.vulkan_available && vk.hw_device_index >= 0 && vk.has_encode_h264) {
        for (VideoCodec vc : {VideoCodec::H264, VideoCodec::HEVC}) {
            if (vc == VideoCodec::HEVC && !vk.has_encode_hevc) continue;
            VideoEncodeConfig bcfg{};
            bcfg.width = 1280;
            bcfg.height = 720;
            bcfg.fps = 60;
            bcfg.bitrate_kbps = 25000;
            bcfg.codec = vc;
            bcfg.backend_pref = EncoderBackendPref::VULKAN;
            bcfg.rc_mode = RateControlMode::CBR;
            FFmpegVideoEncoder enc;
            assert(enc.init(bcfg));

            size_t hi_10f_bytes = 0;
            size_t lo_10f_bytes = 0;
            for (int f = 0; f < 15; ++f) {
                auto bgra = make_test_bgra(1280, 720, static_cast<uint32_t>(50 + f));
                CapturedFrame cf{1280, 720, 1280 * 4, steady_now_us(), bgra.data()};
                EncodedPacket pkt;
                assert(enc.encode(cf, pkt) && !pkt.data.empty());
                if (f >= 5) hi_10f_bytes += pkt.data.size();
            }
            assert(enc.set_bitrate(3000));
            for (int f = 15; f < 30; ++f) {
                auto bgra = make_test_bgra(1280, 720, static_cast<uint32_t>(50 + f));
                CapturedFrame cf{1280, 720, 1280 * 4, steady_now_us(), bgra.data()};
                EncodedPacket pkt;
                assert(enc.encode(cf, pkt) && !pkt.data.empty());
                if (f >= 20) lo_10f_bytes += pkt.data.size();
            }
            assert(lo_10f_bytes * 2 < hi_10f_bytes);
            std::cout << "[PASS] Live ABR set_bitrate on " << enc.name()
                      << ": 25Mbps_10f=" << hi_10f_bytes << "B -> 3Mbps_10f=" << lo_10f_bytes << "B\n";
        }
    }

    // 10. Verify RGB/BGR color channel fidelity (CPU BGRA + Vulkan DMA-BUF zero-copy)
    {
        auto decode_center_bt709 = [](const EncodedPacket& pkt, int& out_r, int& out_g, int& out_b) {
            FFmpegVideoDecoder dec;
            assert(dec.init(pkt.codec, DecoderBackendPref::AUTO));
            DecodedFrame df;
            assert(dec.decode(pkt.data.data(), pkt.data.size(), df));
            assert(df.width >= 64 && df.height >= 64 && !df.y.empty() && !df.u.empty());
            const uint32_t cx = df.width / 2;
            const uint32_t cy = df.height / 2;
            const int Y = df.y[static_cast<size_t>(cy) * df.y_stride + cx];
            int U = 128;
            int V = 128;
            if (df.is_nv12) {
                const size_t uv_idx = static_cast<size_t>(cy / 2) * df.u_stride + static_cast<size_t>(cx / 2) * 2;
                U = df.u[uv_idx + 0];
                V = df.u[uv_idx + 1];
            } else {
                const size_t uv_idx = static_cast<size_t>(cy / 2) * df.u_stride + (cx / 2);
                U = df.u[uv_idx];
                V = df.v[static_cast<size_t>(cy / 2) * df.v_stride + (cx / 2)];
            }
            const float yf = (Y / 255.0f - 16.0f / 255.0f) * (255.0f / 219.0f);
            const float uf = (U / 255.0f - 128.0f / 255.0f) * (255.0f / 224.0f);
            const float vf = (V / 255.0f - 128.0f / 255.0f) * (255.0f / 224.0f);
            out_r = std::clamp<int>(static_cast<int>(std::lround((yf + 1.5748f * vf) * 255.0f)), 0, 255);
            out_g = std::clamp<int>(static_cast<int>(std::lround((yf - 0.1873f * uf - 0.4681f * vf) * 255.0f)), 0, 255);
            out_b = std::clamp<int>(static_cast<int>(std::lround((yf + 1.8556f * uf) * 255.0f)), 0, 255);
        };

        constexpr uint32_t kCW = 256;
        constexpr uint32_t kCH = 256;

        // 10a. CPU BGRA round-trip: Coral (242, 102, 82) and Pure Blue (0, 0, 255)
        {
            VideoEncodeConfig ccfg{};
            ccfg.width = kCW;
            ccfg.height = kCH;
            ccfg.fps = 60;
            ccfg.bitrate_kbps = 10000;
            ccfg.codec = VideoCodec::H264;
            ccfg.prefer_hw = true;
            FFmpegVideoEncoder enc;
            assert(enc.init(ccfg));

            auto run_cpu_color = [&](uint8_t b, uint8_t g, uint8_t r, const char* label) {
                std::vector<uint8_t> bgra(static_cast<size_t>(kCW) * kCH * 4);
                for (size_t i = 0; i < static_cast<size_t>(kCW) * kCH; ++i) {
                    bgra[i * 4 + 0] = b;
                    bgra[i * 4 + 1] = g;
                    bgra[i * 4 + 2] = r;
                    bgra[i * 4 + 3] = 255;
                }
                CapturedFrame cf{};
                cf.width = kCW;
                cf.height = kCH;
                cf.stride = kCW * 4;
                cf.capture_ts_us = steady_now_us();
                cf.bgra_data = bgra.data();
                EncodedPacket pkt{};
                enc.force_keyframe();
                assert(enc.encode(cf, pkt) && !pkt.data.empty());
                int dr = 0, dg = 0, db = 0;
                decode_center_bt709(pkt, dr, dg, db);
                assert(std::abs(dr - static_cast<int>(r)) <= 12);
                assert(std::abs(dg - static_cast<int>(g)) <= 12);
                assert(std::abs(db - static_cast<int>(b)) <= 12);
                (void)label;
            };
            run_cpu_color(82, 102, 242, "Coral");
            run_cpu_color(255, 0, 0, "Blue");
        }

        // 10b. Real Vulkan & VAAPI DMA-BUF zero-copy round-trip on XR24, AR24, and XB24
        if (vk.vulkan_available && vk.hw_device_index >= 0 && vk.has_encode_h264) {
            int drm_fd = ::open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
            void* gbm_lib = (drm_fd >= 0) ? ::dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL) : nullptr;
            if (gbm_lib) {
                struct gbm_device;
                struct gbm_bo;
                using fn_create_dev = gbm_device* (*)(int);
                using fn_destroy_dev = void (*)(gbm_device*);
                using fn_create_bo_mods = gbm_bo* (*)(gbm_device*, uint32_t, uint32_t, uint32_t, const uint64_t*, unsigned int);
                using fn_bo_map = void* (*)(gbm_bo*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t*, void**);
                using fn_bo_unmap = void (*)(gbm_bo*, void*);
                using fn_bo_get_fd = int (*)(gbm_bo*);
                using fn_bo_destroy = void (*)(gbm_bo*);

                auto p_create_dev = reinterpret_cast<fn_create_dev>(::dlsym(gbm_lib, "gbm_create_device"));
                auto p_destroy_dev = reinterpret_cast<fn_destroy_dev>(::dlsym(gbm_lib, "gbm_device_destroy"));
                auto p_create_bo_mods = reinterpret_cast<fn_create_bo_mods>(::dlsym(gbm_lib, "gbm_bo_create_with_modifiers"));
                auto p_bo_map = reinterpret_cast<fn_bo_map>(::dlsym(gbm_lib, "gbm_bo_map"));
                auto p_bo_unmap = reinterpret_cast<fn_bo_unmap>(::dlsym(gbm_lib, "gbm_bo_unmap"));
                auto p_bo_get_fd = reinterpret_cast<fn_bo_get_fd>(::dlsym(gbm_lib, "gbm_bo_get_fd"));
                auto p_bo_destroy = reinterpret_cast<fn_bo_destroy>(::dlsym(gbm_lib, "gbm_bo_destroy"));

                gbm_device* gbm = (p_create_dev && p_destroy_dev && p_create_bo_mods &&
                                   p_bo_map && p_bo_unmap && p_bo_get_fd && p_bo_destroy)
                                      ? p_create_dev(drm_fd)
                                      : nullptr;
                if (gbm) {
                    constexpr uint32_t kXr24 = 0x34325258u; // DRM_FORMAT_XRGB8888: [B,G,R,X]
                    constexpr uint32_t kAr24 = 0x34325241u; // DRM_FORMAT_ARGB8888: [B,G,R,A]
                    constexpr uint32_t kXb24 = 0x34324258u; // DRM_FORMAT_XBGR8888: [R,G,B,X]
                    constexpr uint32_t kGbmTransferWrite = (1u << 1);
                    constexpr uint64_t kLinearMod = 0ULL;

                    struct DmabufCase {
                        uint32_t fourcc;
                        uint8_t b0, b1, b2, b3;
                        const char* tag;
                    };
                    const DmabufCase cases[] = {
                        {kXr24, 82, 102, 242, 255, "XR24"},
                        {kAr24, 82, 102, 242, 255, "AR24"},
                        {kXb24, 242, 102, 82, 255, "XB24"},
                    };

                    auto extract_rgb = [](const DecodedFrame& df, int& out_r, int& out_g, int& out_b) {
                        assert(df.width >= 64 && df.height >= 64 && !df.y.empty() && !df.u.empty());
                        const uint32_t cx = df.width / 2;
                        const uint32_t cy = df.height / 2;
                        const int Y = df.y[static_cast<size_t>(cy) * df.y_stride + cx];
                        int U = 128;
                        int V = 128;
                        if (df.is_nv12) {
                            const size_t uv_idx = static_cast<size_t>(cy / 2) * df.u_stride + static_cast<size_t>(cx / 2) * 2;
                            U = df.u[uv_idx + 0];
                            V = df.u[uv_idx + 1];
                        } else {
                            const size_t uv_idx = static_cast<size_t>(cy / 2) * df.u_stride + (cx / 2);
                            U = df.u[uv_idx];
                            V = df.v[static_cast<size_t>(cy / 2) * df.v_stride + (cx / 2)];
                        }
                        const float yf = (Y / 255.0f - 16.0f / 255.0f) * (255.0f / 219.0f);
                        const float uf = (U / 255.0f - 128.0f / 255.0f) * (255.0f / 224.0f);
                        const float vf = (V / 255.0f - 128.0f / 255.0f) * (255.0f / 224.0f);
                        out_r = std::clamp<int>(static_cast<int>(std::lround((yf + 1.5748f * vf) * 255.0f)), 0, 255);
                        out_g = std::clamp<int>(static_cast<int>(std::lround((yf - 0.1873f * uf - 0.4681f * vf) * 255.0f)), 0, 255);
                        out_b = std::clamp<int>(static_cast<int>(std::lround((yf + 1.8556f * uf) * 255.0f)), 0, 255);
                    };

                    int coral_r = 0, coral_g = 0, coral_b = 0;
                    for (EncoderBackendPref bpref : {EncoderBackendPref::VULKAN, EncoderBackendPref::VAAPI}) {
                        for (const auto& c : cases) {
                            gbm_bo* bo = p_create_bo_mods(gbm, kCW, kCH, c.fourcc, &kLinearMod, 1);
                            assert(bo != nullptr);
                            uint32_t stride = 0;
                            void* map_data = nullptr;
                            auto* base = static_cast<uint8_t*>(
                                p_bo_map(bo, 0, 0, kCW, kCH, kGbmTransferWrite, &stride, &map_data));
                            assert(base != nullptr);
                            for (uint32_t y = 0; y < kCH; ++y) {
                                uint8_t* row = base + static_cast<size_t>(y) * stride;
                                for (uint32_t x = 0; x < kCW; ++x) {
                                    row[x * 4 + 0] = c.b0;
                                    row[x * 4 + 1] = c.b1;
                                    row[x * 4 + 2] = c.b2;
                                    row[x * 4 + 3] = c.b3;
                                }
                            }
                            p_bo_unmap(bo, map_data);
                            int fd = p_bo_get_fd(bo);
                            assert(fd >= 0);

                            VideoEncodeConfig vcfg{};
                            vcfg.width = kCW;
                            vcfg.height = kCH;
                            vcfg.fps = 60;
                            vcfg.bitrate_kbps = 10000;
                            vcfg.codec = VideoCodec::H264;
                            vcfg.backend_pref = bpref;
                            FFmpegVideoEncoder enc;
                            assert(enc.init(vcfg));

                            FFmpegVideoDecoder dec;
                            assert(dec.init(VideoCodec::H264, DecoderBackendPref::AUTO));

                            // Encode & decode 3 frames per case so both priming (f=0) and
                            // steady-state single-push DMA-BUF frames (f=1,2) are verified.
                            for (int f = 0; f < 3; ++f) {
                                CapturedFrame cf{};
                                cf.width = kCW;
                                cf.height = kCH;
                                cf.capture_ts_us = steady_now_us();
                                cf.dmabuf_fd = fd;
                                cf.drm_format = c.fourcc;
                                cf.drm_modifier = kLinearMod;
                                cf.dmabuf_offset = 0;
                                cf.dmabuf_stride = stride;
                                cf.dmabuf_size = static_cast<uint32_t>(static_cast<size_t>(stride) * kCH);

                                EncodedPacket pkt{};
                                if (f == 0) enc.force_keyframe();
                                assert(enc.encode(cf, pkt) && !pkt.data.empty());
                                assert(enc.is_zero_copy());

                                DecodedFrame df;
                                assert(dec.decode(pkt.data.data(), pkt.data.size(), df));
                                int dr = 0, dg = 0, db = 0;
                                extract_rgb(df, dr, dg, db);
                                assert(std::abs(dr - 242) <= 12);
                                assert(std::abs(dg - 102) <= 12);
                                assert(std::abs(db - 82) <= 12);
                                coral_r = dr;
                                coral_g = dg;
                                coral_b = db;
                            }

                            ::close(fd);
                            p_bo_destroy(bo);
                        }
                    }
                    std::cout << "[PASS] Color fidelity (CPU BGRA + Vulkan & VAAPI DMA-BUF XR24/AR24/XB24 zero-copy): "
                              << "Coral -> RGB(" << coral_r << "," << coral_g << "," << coral_b << ")\n";
                    p_destroy_dev(gbm);
                }
            }
            if (gbm_lib) ::dlclose(gbm_lib);
            if (drm_fd >= 0) ::close(drm_fd);
        }
    }

    return 0;
}
