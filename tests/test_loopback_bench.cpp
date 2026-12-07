#include "../core/crypto.hpp"
#include "../core/net_socket.hpp"
#include "../core/session.hpp"
#include "../core/video_transport.hpp"
#include "../platform/linux/ffmpeg_decoder.hpp"
#include "../platform/linux/ffmpeg_encoder.hpp"
#include "../platform/linux/linux_backend.hpp"

#include <cassert>
#include <chrono>
#include <iostream>
#include <thread>

using namespace novadesk;

namespace {

bool run_codec_bench(VideoCodec codec, const char* label, int num_frames, bool enforce_fps) {
    auto backend = create_linux_host_backend(true);
    assert(backend.capture != nullptr);
    auto& cap = *backend.capture;
    auto disps = cap.list_displays();
    assert(!disps.empty());
    cap.select_display(0);

    CapturedFrame first{};
    bool got_first = false;
    for (int attempt = 0; attempt < 80; ++attempt) {
        if (cap.capture_frame(first) && first.width > 0 && first.height > 0) {
            got_first = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    assert(got_first);

    FFmpegVideoEncoder enc;
    VideoEncodeConfig ecfg{};
    ecfg.width = first.width;
    ecfg.height = first.height;
    ecfg.fps = 60;
    ecfg.bitrate_kbps = 25000;
    ecfg.codec = codec;
    ecfg.prefer_hw = true;
    ecfg.backend_pref = EncoderBackendPref::VULKAN;
    assert(enc.init(ecfg));
    FFmpegVideoDecoder dec;
    assert(dec.init(codec, DecoderBackendPref::VULKAN));

    Bytes32 secret{}, cn{}, hn{};
    csprng_bytes(secret.data(), 32);
    csprng_bytes(cn.data(), 32);
    csprng_bytes(hn.data(), 32);

    SessionCipher tx_c, rx_c;
    tx_c.init(secret, cn, hn, true);
    rx_c.init(secret, cn, hn, false);

    UdpSocket tx_sock, rx_sock;
    assert(tx_sock.bind_any(0));
    assert(rx_sock.bind_any(0));
    tx_sock.configure_buffers();
    rx_sock.configure_buffers();
    Endpoint dst = UdpSocket::resolve("127.0.0.1", rx_sock.local_port());

    VideoFragmenter fragger;
    VideoReassembler reasm;

    double sum_cap_ms = 0, sum_enc_ms = 0, sum_dec_ms = 0;
    int decoded_cnt = 0;
    bool saw_dmabuf = false;
    bool saw_zero_copy = false;
    uint64_t udp_seq = 1;
    uint8_t udp_buf[2048];
    std::vector<uint8_t> dec_payload;
    std::vector<ReassembledFrame> out_frames;

    auto bench_start = std::chrono::steady_clock::now();
    for (int f = 1; f <= num_frames; ++f) {
        auto frame_start = std::chrono::steady_clock::now();

        CapturedFrame cf;
        uint64_t t0 = steady_now_us();
        assert(cap.capture_frame(cf));
        uint64_t t1 = steady_now_us();
        if (cf.dmabuf_fd >= 0) saw_dmabuf = true;

        EncodedPacket epkt;
        bool eok = enc.encode(cf, epkt);
        uint64_t t2 = steady_now_us();
        if (eok) {
            cap.set_zero_copy_consumer(enc.is_zero_copy());
            if (enc.is_zero_copy()) saw_zero_copy = true;
        } else {
            cap.set_zero_copy_consumer(false);
            assert(cap.capture_frame(cf));
            eok = enc.encode(cf, epkt);
            assert(eok);
        }

        uint8_t vflags = video_flags_from_codec(epkt.codec);
        if (epkt.is_keyframe) vflags |= kVideoFlagKeyframe;
        auto frags = fragger.fragment_frame(static_cast<uint32_t>(f), vflags, cf.capture_ts_us,
                                            epkt.data.data(), epkt.data.size());
        for (const auto& frag : frags) {
            auto pkt = build_udp_packet(777, udp_seq++, tx_c, true, frag.data(), frag.size());
            assert(tx_sock.send_to(pkt.data(), pkt.size(), dst));
        }

        // Drain UDP socket
        while (true) {
            Endpoint src;
            int n = rx_sock.recv_from(udp_buf, sizeof(udp_buf), src, 2);
            if (n <= 0) break;
            if (parse_udp_packet(udp_buf, static_cast<size_t>(n), 777, rx_c, true, dec_payload)) {
                out_frames.clear();
                reasm.push_fragment(dec_payload.data(), dec_payload.size(), out_frames);
                for (const auto& rf : out_frames) {
                    DecodedFrame df;
                    uint64_t d0 = steady_now_us();
                    if (dec.decode(rf.data.data(), rf.data.size(), df)) {
                        uint64_t d1 = steady_now_us();
                        sum_dec_ms += (d1 - d0) / 1000.0;
                        ++decoded_cnt;
                    }
                }
            }
            if (decoded_cnt >= f) break;
        }

        sum_cap_ms += (t1 - t0) / 1000.0;
        sum_enc_ms += (t2 - t1) / 1000.0;

        auto elapsed = std::chrono::steady_clock::now() - frame_start;
        auto target = std::chrono::microseconds(16666);
        if (elapsed < target) std::this_thread::sleep_for(target - elapsed);
    }

    double total_secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - bench_start).count();
    double fps = decoded_cnt / total_secs;
    double avg_cap = sum_cap_ms / num_frames;
    double avg_enc = sum_enc_ms / num_frames;
    double avg_dec = sum_dec_ms / std::max(1, decoded_cnt);

    std::cout << "[BENCH " << label << "] backend=" << backend.label
              << " encoder=" << enc.name()
              << " decoder=" << dec.name()
              << " dmabuf=" << (saw_dmabuf ? "yes" : "no")
              << " zero_copy=" << (saw_zero_copy ? "yes" : "no")
              << " res=" << first.width << "x" << first.height
              << " decoded=" << decoded_cnt << "/" << num_frames
              << " fps=" << fps
              << " cap=" << avg_cap << "ms"
              << " enc=" << avg_enc << "ms"
              << " dec=" << avg_dec << "ms"
              << " pipeline=" << (avg_cap + avg_enc + avg_dec) << "ms\n";

    assert(decoded_cnt >= num_frames - 2);
    if (enforce_fps) {
        assert(fps >= 50.0);
    }
    return true;
}

bool verify_vaapi_resolution(VideoCodec codec, uint32_t w, uint32_t h) {
    FFmpegVideoEncoder enc;
    if (!enc.init(w, h, 60, 25000, codec, true)) return false;
    std::vector<uint8_t> bgra(static_cast<size_t>(w) * h * 4, 0x3A);
    CapturedFrame cf;
    cf.width = w;
    cf.height = h;
    cf.stride = w * 4;
    cf.capture_ts_us = steady_now_us();
    cf.bgra_data = bgra.data();
    EncodedPacket epkt;
    if (!enc.encode(cf, epkt) || epkt.data.empty()) return false;
    std::cout << "[PASS VAAPI " << enc.name() << "] encoded " << w << "x" << h
              << " bytes=" << epkt.data.size() << "\n";
    return true;
}

} // namespace

int main(int argc, char** argv) {
    int num_frames = 90;
    bool enforce_fps = true;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--frames" && i + 1 < argc) {
            num_frames = std::max(4, std::atoi(argv[++i]));
            if (num_frames < 90) enforce_fps = false;
        }
    }
    run_codec_bench(VideoCodec::H264, "H264_VULKAN", num_frames, enforce_fps);
    run_codec_bench(VideoCodec::HEVC, "HEVC_VULKAN", num_frames, enforce_fps);
    if (enforce_fps) {
        const uint32_t presets[4][2] = {{1920, 1200}, {2560, 1600}, {3440, 1440}, {3840, 2160}};
        for (const auto& r : presets) {
            assert(verify_vaapi_resolution(VideoCodec::H264, r[0], r[1]));
            assert(verify_vaapi_resolution(VideoCodec::HEVC, r[0], r[1]));
        }
    }
    std::cout << "ALL LOOPBACK BENCHMARK TESTS PASSED\n";
    return 0;
}
