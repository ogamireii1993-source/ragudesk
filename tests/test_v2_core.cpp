#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../core/congestion.hpp"
#include "../core/fec.hpp"
#include "../core/mouse_input.hpp"
#include "../core/net_socket.hpp"
#include "../core/protocol.hpp"
#include "../core/session.hpp"
#include "../core/stun.hpp"
#include "../core/video_transport.hpp"

#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <numeric>
#include <thread>
#include <vector>

using namespace novadesk;

namespace {

void test_rs_fec_recovery() {
    for (size_t k : {8u, 24u, 64u}) {
        const size_t m = 4;
        const size_t shard_len = 1300;
        std::vector<std::vector<uint8_t>> orig(k, std::vector<uint8_t>(shard_len));
        std::vector<const uint8_t*> ptrs(k);
        for (size_t i = 0; i < k; ++i) {
            for (size_t j = 0; j < shard_len; ++j) {
                orig[i][j] = static_cast<uint8_t>((i * 37 + j * 13 + (i ^ j)) & 0xFF);
            }
            ptrs[i] = orig[i].data();
        }

        std::vector<std::vector<uint8_t>> parity;
        auto t0 = std::chrono::steady_clock::now();
        assert(RsFecEncoder::encode_parity(ptrs, shard_len, static_cast<uint8_t>(m), parity));
        assert(parity.size() == m);

        std::vector<std::vector<uint8_t>> all_shards(k + m);
        std::vector<uint8_t> present(k + m, 1);
        for (size_t i = 0; i < k; ++i) all_shards[i] = orig[i];
        for (size_t p = 0; p < m; ++p) all_shards[k + p] = parity[p];

        // Drop up to m shards including edge shards
        size_t drops[4] = {0, k / 3, (2 * k) / 3, k - 1};
        for (size_t d : drops) {
            present[d] = 0;
            all_shards[d].clear();
        }

        assert(RsFecDecoder::recover(k, m, shard_len, all_shards, present));
        auto t1 = std::chrono::steady_clock::now();
        for (size_t i = 0; i < k; ++i) {
            assert(present[i] == 1);
            assert(all_shards[i] == orig[i]);
        }
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::cout << "[PASS] RS FEC GF(2^8) k=" << k << " m=" << m
                  << " recovered 4 erasures byte-identically in " << ms << " ms\n";
    }
}

void test_video_transport_fec_roundtrip() {
    VideoFragmenter frag;
    VideoReassembler reasm;

    // 15 KB frame -> 12 fragments (last fragment smaller than kUdpFragPayload)
    std::vector<uint8_t> frame_data(15000);
    for (size_t i = 0; i < frame_data.size(); ++i) {
        frame_data[i] = static_cast<uint8_t>((i * 29 + 7) & 0xFF);
    }

    uint8_t flags = kVideoFlagKeyframe | kVideoFlagAv1 | kVideoFlag444;
    auto frags = frag.fragment_frame(42, flags, 987654321ULL, frame_data.data(), frame_data.size());
    assert(frags.size() == 12);
    auto fec = frag.generate_fec_packets(42, flags, 987654321ULL, frags, 3);
    assert(fec.size() == 3);

    std::vector<ReassembledFrame> out;
    // Drop fragments #2, #7, and the tail #11; feed the rest + all 3 FEC packets
    for (size_t i = 0; i < frags.size(); ++i) {
        if (i == 2 || i == 7 || i == 11) continue;
        reasm.push_fragment(frags[i].data(), frags[i].size(), out);
    }
    assert(out.empty());

    for (const auto& fp : fec) {
        reasm.push_fec_packet(fp.data(), fp.size(), out);
    }
    assert(out.size() == 1);
    assert(out[0].frame_id == 42);
    assert(out[0].video_flags == flags);
    assert(out[0].data == frame_data);
    assert(reasm.fec_recovered() == 3);
    assert(reasm.nacks_sent() == 0);
    std::cout << "[PASS] VideoFragmenter+VideoReassembler FEC recovered 3 dropped frags (incl. tail) with 0 NACKs\n";
}

void test_multi_block_fec() {
    AdaptiveBitrateController abr;
    for (size_t count : {65u, 128u, 129u, 201u}) {
        VideoFragmenter tx;
        VideoReassembler rx;
        std::vector<uint8_t> source(kUdpFragPayload * (count - 1) + 37);
        std::iota(source.begin(), source.end(), 0);
        auto fragments = tx.fragment_frame(1, kVideoFlagKeyframe, 1, source.data(), source.size());
        const auto budget = abr.recommended_fec_parity(count, FecMode::STRONG);
        auto repairs = tx.generate_fec_packets(1, kVideoFlagKeyframe, 1, fragments, budget);
        assert(!repairs.empty() && repairs.size() <= (count + 3) / 4);
        assert(abr.recommended_fec_parity(count, FecMode::AUTO) == 0);
        std::vector<ReassembledFrame> frames;
        for (size_t i = 1; i + 1 < count; ++i)
            rx.push_fragment(fragments[i].data(), fragments[i].size(), frames);
        for (const auto& packet : repairs)
            rx.push_fec_packet(packet.data(), packet.size(), frames);
        assert(frames.size() == 1 && frames.front().data == source);
        assert(rx.fec_recovered() == 2);
    }
    std::cout << "[PASS] Multi-block FEC repairs head and tail of large keyframes\n";
}

void test_adaptive_bitrate_controller() {
    AdaptiveBitrateController abr;
    abr.configure(4000, 50000, 30000);
    assert(abr.target_kbps() == 30000);

    // Baseline RTT 2ms, 0% loss -> 0% FecMode::AUTO LAN overhead
    uint64_t t = 1000000ULL;
    abr.on_rtt_sample(2000);
    abr.on_tx_stats(100, 0, t);
    assert(abr.recommended_fec_parity(20, FecMode::AUTO) == 0);
    assert(abr.recommended_fec_parity(20, FecMode::STRONG) >= 4);

    // Simulate 5% packet loss + 40ms queuing RTT spike
    t += 500000ULL;
    abr.on_rtt_sample(65000);
    abr.on_rtt_sample(65000);
    abr.on_rtt_sample(65000);
    abr.on_rtt_sample(65000);
    bool dropped = abr.on_tx_stats(300, 12, t);
    assert(dropped);
    uint32_t reduced = abr.target_kbps();
    assert(reduced < 30000 && reduced >= 4000);
    assert(abr.recommended_fec_parity(20, FecMode::AUTO) > 0);
    assert(abr.recommended_fec_parity(129, FecMode::AUTO) > 0);
    assert(abr.recommended_fec_parity(20, FecMode::OFF) == 0);

    // Clear link: RTT back to 2ms, 0 new NACKs over 2s -> bitrate recovers smoothly
    for (int i = 0; i < 16; ++i) abr.on_rtt_sample(2000);
    for (int step = 1; step <= 8; ++step) {
        t += 500000ULL;
        abr.on_tx_stats(300 + static_cast<uint64_t>(step) * 200, 12, t);
    }
    assert(abr.target_kbps() > reduced);
    std::cout << "[PASS] AdaptiveBitrateController congested=" << reduced
              << "kbps recovered=" << abr.target_kbps() << "kbps\n";
}

void test_sparse_bitrate_feedback() {
    AdaptiveBitrateController abr;
    abr.configure(2000, 30000, 30000);
    uint64_t now = 1000000;
    uint64_t packets = 100;
    abr.on_tx_stats(packets, 0, now);
    auto step = [&](uint64_t sent, uint64_t nacks) {
        packets += sent;
        now += 250000;
        abr.on_tx_stats(packets, nacks, now);
    };

    // One burst followed by a quiet 30 FPS desktop (7-8 packets per tick).
    step(100, 10);
    const auto reduced = abr.target_kbps();
    assert(reduced == 25500 && abr.loss_permille() == 25);
    for (int i = 0; i < 36; ++i) {
        step(7 + (i % 2), 10);
        assert(abr.target_kbps() >= reduced);
    }
    assert(abr.loss_permille() == 0 && abr.target_kbps() > reduced);
    assert(abr.recommended_fec_parity(8, FecMode::AUTO) == 0);

    // Delay reports arrive more slowly than the controller evaluates.
    abr.reset(30000);
    abr.on_rtt_sample(2000);
    step(100, 0);
    abr.on_rtt_sample(250000);
    step(100, 0);
    assert(abr.target_kbps() == reduced);
    for (int i = 0; i < 4; ++i) step(100, 0);
    assert(abr.target_kbps() == reduced);
    abr.on_rtt_sample(250000);
    step(100, 0);
    assert(abr.target_kbps() < reduced);
    std::cout << "[PASS] Sparse loss recovery and one bitrate cut per fresh delay report\n";
}

void test_stun_rfc5389_vector() {
    std::array<uint8_t, 12> txid{};
    auto req = build_stun_binding_request(txid);
    assert(req.size() == 20);
    assert(req[0] == 0x00 && req[1] == 0x01); // Binding Request

    // Construct RFC 5389 Binding Success Response with XOR-MAPPED-ADDRESS = 192.0.2.1:32853
    // Port 32853 = 0x8055 ^ 0x2112 = 0xA147
    // IP 192.0.2.1 = 0xC0000201 ^ 0x2112A442 = 0xE112A643
    std::vector<uint8_t> resp(32, 0);
    resp[0] = 0x01; resp[1] = 0x01; // Binding Success Response
    resp[2] = 0x00; resp[3] = 0x0C; // length = 12 bytes
    resp[4] = 0x21; resp[5] = 0x12; resp[6] = 0xA4; resp[7] = 0x42; // Magic Cookie
    std::memcpy(resp.data() + 8, txid.data(), 12);
    // Attr XOR-MAPPED-ADDRESS (0x0020, len=8)
    resp[20] = 0x00; resp[21] = 0x20;
    resp[22] = 0x00; resp[23] = 0x08;
    resp[24] = 0x00; resp[25] = 0x01; // IPv4
    resp[26] = 0xA1; resp[27] = 0x47;
    resp[28] = 0xE1; resp[29] = 0x12; resp[30] = 0xA6; resp[31] = 0x43;

    std::string ip;
    uint16_t port = 0;
    assert(parse_stun_binding_response(resp.data(), resp.size(), txid, ip, port));
    assert(ip == "192.0.2.1");
    assert(port == 32853);
    std::cout << "[PASS] RFC 5389 STUN XOR-MAPPED-ADDRESS parsed " << ip << ":" << port << "\n";
}

void test_stream_config_v2_roundtrip() {
    StreamConfig cfg{};
    apply_stream_preset(cfg, StreamPreset::CINEMA_4K_HDR);
    cfg.chroma = ChromaFormat::YUV444;
    cfg.encoder_pref = EncoderBackendPref::VULKAN;
    cfg.intra_refresh = 1;
    cfg.mic_enabled = 1;
    cfg.mute_host_audio = 1;
    cfg.audio_bitrate_kbps = 192;

    ByteWriter w;
    write_stream_config_v2_ext(w, cfg);

    ByteReader r(w.data());
    StreamConfig decoded{};
    assert(read_stream_config_v2_ext(r, decoded));
    assert(decoded.chroma == ChromaFormat::YUV444);
    assert(decoded.color_depth == ColorDepth::BIT10_HDR);
    assert(decoded.encoder_pref == EncoderBackendPref::VULKAN);
    assert(decoded.rc_mode == RateControlMode::VBR);
    assert(decoded.intra_refresh == 1);
    assert(decoded.abr_enabled == 1);
    assert(decoded.fec_mode == FecMode::AUTO);
    assert(decoded.mic_enabled == 1);
    assert(decoded.mute_host_audio == 1);
    assert(decoded.audio_bitrate_kbps == 192);
    assert(decoded.preset == StreamPreset::CINEMA_4K_HDR);

    // Backward compat: v1.3 short trailing buffer leaves defaults intact
    ByteReader empty_r(nullptr, 0);
    StreamConfig v13{};
    assert(!read_stream_config_v2_ext(empty_r, v13));
    assert(v13.chroma == ChromaFormat::YUV420);
    assert(v13.encoder_pref == EncoderBackendPref::AUTO);

    assert(video_codec_from_flags(kVideoFlagKeyframe | kVideoFlagAv1) == VideoCodec::AV1);
    assert(video_codec_from_flags(kVideoFlagHevc) == VideoCodec::HEVC);
    assert(video_codec_from_flags(kVideoFlagKeyframe) == VideoCodec::H264);
    std::cout << "[PASS] StreamConfig v2 serialization + v1.3 backward compatibility verified\n";
}

void test_mouse_buttons() {
    MouseButtons buttons;
    struct Event {
        uint8_t button, down;
        float x, y;
        bool operator==(const Event&) const = default;
    };
    std::vector<Event> events;
    auto send = [&](TcpMsgType type, const std::vector<uint8_t>& payload) {
        ByteReader r(payload);
        events.push_back({r.read_u8(), r.read_u8(), r.read_f32(), r.read_f32()});
        assert(type == TcpMsgType::INPUT_MOUSE_BUTTON && r.ok() && r.remaining() == 0);
    };

    buttons.update(0, true, 0, 0, send);
    buttons.update(6, true, 0, 0, send);
    buttons.update(1, false, 0, 0, send); // Local control, no remote press.
    assert(buttons.empty() && events.empty());
    for (uint8_t b = 1; b <= 5; ++b) {
        buttons.update(b, true, 0.25f, 0.75f, send);
        buttons.update(b, true, 0.25f, 0.75f, send);
    }
    buttons.update(3, false, 0.5f, 1.0f, send);
    assert(!buttons.empty());
    buttons.release_all(send); // Lost focus during a drag.
    buttons.release_all(send); // Also lost capture.
    buttons.update(1, false, 0, 0, send); // Delayed physical release.
    assert(buttons.empty());
    buttons.update(1, true, -1, -1, send);
    buttons.update(1, false, -1, -1, send);
    const std::vector<Event> expected{
        {1, 1, 0.25f, 0.75f}, {2, 1, 0.25f, 0.75f}, {3, 1, 0.25f, 0.75f},
        {4, 1, 0.25f, 0.75f}, {5, 1, 0.25f, 0.75f}, {3, 0, 0.5f, 1.0f},
        {1, 0, -1, -1}, {2, 0, -1, -1}, {4, 0, -1, -1}, {5, 0, -1, -1},
        {1, 1, -1, -1}, {1, 0, -1, -1}
    };
    assert(buttons.empty() && events == expected);
    std::cout << "[PASS] Mouse buttons release once in place on focus or capture loss\n";
}

void test_stream_presets_all() {
    StreamConfig desk{};
    apply_stream_preset(desk, StreamPreset::DESKTOP_444);
    assert(desk.preset == StreamPreset::DESKTOP_444);
    assert(desk.target_fps == 60);
    assert(desk.bitrate_kbps == 25000);
    assert(desk.video_codec == VideoCodec::H264);
    assert(desk.chroma == ChromaFormat::YUV444);
    assert(desk.color_depth == ColorDepth::BIT8_SDR);
    assert(desk.rc_mode == RateControlMode::VBR);
    assert(desk.fec_mode == FecMode::AUTO);

    StreamConfig game{};
    apply_stream_preset(game, StreamPreset::GAMING_ULL);
    assert(game.preset == StreamPreset::GAMING_ULL);
    assert(game.target_fps == 120);
    assert(game.bitrate_kbps == 35000);
    assert(game.chroma == ChromaFormat::YUV420);
    assert(game.rc_mode == RateControlMode::CBR);
    assert(game.intra_refresh == 1);
    assert(game.low_latency_mode == 1);
    assert(game.fec_mode == FecMode::AUTO);

    StreamConfig cinema{};
    apply_stream_preset(cinema, StreamPreset::CINEMA_4K_HDR);
    assert(cinema.preset == StreamPreset::CINEMA_4K_HDR);
    assert(cinema.target_fps == 60);
    assert(cinema.bitrate_kbps == 60000);
    assert(cinema.video_codec == VideoCodec::HEVC);
    assert(cinema.chroma == ChromaFormat::YUV420);
    assert(cinema.color_depth == ColorDepth::BIT10_HDR);
    assert(cinema.rc_mode == RateControlMode::VBR);

    StreamConfig wan{};
    apply_stream_preset(wan, StreamPreset::WAN_SAVER);
    assert(wan.preset == StreamPreset::WAN_SAVER);
    assert(wan.target_fps == 60);
    assert(wan.bitrate_kbps == 10000);
    assert(wan.video_codec == VideoCodec::HEVC);
    assert(wan.audio_codec == AudioCodec::OPUS);
    assert(wan.audio_bitrate_kbps == 96);
    assert(wan.rc_mode == RateControlMode::CBR);
    assert(wan.abr_enabled == 1);
    assert(wan.fec_mode == FecMode::STRONG);

    std::cout << "[PASS] StreamPreset profiles (DESKTOP_444, GAMING_ULL, CINEMA_4K_HDR, WAN_SAVER) verified\n";
}

void test_session_caps_negotiation() {
    auto run_pair = [](uint32_t host_caps, uint32_t cli_caps) {
        TcpListener lst;
        assert(lst.listen_on(0, "127.0.0.1"));
        HandshakeResult host_res{};
        std::thread srv([&]() {
            TcpSocket cs = lst.accept_one(3000);
            assert(cs.valid());
            SessionCipher hc;
            std::vector<RemoteDisplayInfo> disps{{0, 0, 0, 1920, 1080, 60, 1, "Disp0"}};
            host_res = perform_host_handshake(
                cs, "123456", 47990, "CapHost", [&] { return disps; }, hc, true, "hostid", nullptr, host_caps);
        });
        TcpSocket cli = TcpSocket::connect_to("127.0.0.1", lst.local_port(), 3000);
        assert(cli.valid());
        SessionCipher cc;
        StreamConfig cfg{};
        HandshakeResult cli_res = perform_client_handshake(
            cli, "123456", cfg, "CapClient", cc, true, "cid1", "", false, cli_caps);
        srv.join();
        lst.close();
        assert(host_res.ok && cli_res.ok);
        assert(cli_res.displays.size() == 1 && cli_res.displays.front().width == 1920);
        assert(host_res.peer_caps == cli_caps);
        assert(cli_res.peer_caps == host_caps);
    };

    const uint32_t hcaps = kCapHevc | kCapAv1 | kCapChroma444 | kCapHdr10 | kCapVulkanZeroCopy;
    const uint32_t ccaps = kCapHevc | kCapAv1 | kCapOpus | kCapFec;
    run_pair(hcaps, ccaps);
    run_pair(0, 0); // v1.3 compatibility without caps trailer
    std::cout << "[PASS] HELLO/HELLO_ACK SessionCaps negotiation + v1.3 zero-caps compatibility\n";
}

} // namespace

int main() {
    test_mouse_buttons();
    test_rs_fec_recovery();
    test_video_transport_fec_roundtrip();
    test_multi_block_fec();
    test_adaptive_bitrate_controller();
    test_sparse_bitrate_feedback();
    test_stun_rfc5389_vector();
    test_stream_config_v2_roundtrip();
    test_stream_presets_all();
    test_session_caps_negotiation();
    return 0;
}
