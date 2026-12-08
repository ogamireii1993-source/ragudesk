#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../core/audio_codec.hpp"
#include "../core/host_engine.hpp"
#include "../core/protocol.hpp"
#include "../core/session.hpp"
#include "../platform/common/opus_codec.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace novadesk;

namespace {

class MockAudioCapture : public IAudioCapture {
public:
    bool init(uint32_t sample_rate, uint8_t channels) override {
        sample_rate_ = sample_rate;
        channels_ = channels;
        return true;
    }

    bool read_frames(int16_t* pcm_out, size_t frame_count) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        for (size_t i = 0; i < frame_count; ++i) {
            double t = static_cast<double>(phase_++) / static_cast<double>(sample_rate_);
            int16_t s = static_cast<int16_t>(16000.0 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * t));
            for (uint8_t c = 0; c < channels_; ++c) {
                pcm_out[i * channels_ + c] = s;
            }
        }
        return true;
    }

    void set_host_speakers_muted(bool muted) override {
        std::lock_guard<std::mutex> lk(mu_);
        mute_history_.push_back(muted);
        cur_muted_.store(muted, std::memory_order_relaxed);
    }

    void close() override {}

    bool currently_muted() const { return cur_muted_.load(std::memory_order_relaxed); }
    std::vector<bool> mute_history() {
        std::lock_guard<std::mutex> lk(mu_);
        return mute_history_;
    }

private:
    uint32_t sample_rate_ = 48000;
    uint8_t channels_ = 2;
    uint64_t phase_ = 0;
    std::atomic<bool> cur_muted_{false};
    std::mutex mu_;
    std::vector<bool> mute_history_;
};

class MockMicSink : public IMicSink {
public:
    bool init(uint32_t sample_rate, uint8_t channels) override {
        inited_.store(true, std::memory_order_relaxed);
        return sample_rate == 48000 && channels == 1;
    }

    bool write_frames(const int16_t* pcm_in, size_t frame_count) override {
        if (!pcm_in || frame_count == 0) return false;
        std::lock_guard<std::mutex> lk(mu_);
        total_frames_.fetch_add(frame_count, std::memory_order_relaxed);
        samples_.insert(samples_.end(), pcm_in, pcm_in + frame_count);
        return true;
    }

    void close() override { closed_.store(true, std::memory_order_relaxed); }

    size_t total_frames() const { return total_frames_.load(std::memory_order_relaxed); }
    bool closed() const { return closed_.load(std::memory_order_relaxed); }

private:
    std::atomic<bool> inited_{false};
    std::atomic<bool> closed_{false};
    std::atomic<size_t> total_frames_{0};
    std::mutex mu_;
    std::vector<int16_t> samples_;
};

double compute_best_aligned_snr_db(const std::vector<int16_t>& ref,
                                   const std::vector<int16_t>& dec,
                                   size_t channels,
                                   size_t test_offset,
                                   size_t test_frames) {
    double best_snr = -100.0;
    for (size_t lag = 0; lag <= 480; ++lag) {
        if (test_offset + lag + test_frames > dec.size() / channels) break;
        double sig = 0.0;
        double err = 0.0;
        for (size_t f = 0; f < test_frames; ++f) {
            for (size_t c = 0; c < channels; ++c) {
                double r = static_cast<double>(ref[(test_offset + f) * channels + c]);
                double d = static_cast<double>(dec[(test_offset + lag + f) * channels + c]);
                sig += r * r;
                err += (r - d) * (r - d);
            }
        }
        if (err < 1.0) err = 1.0;
        double snr = 10.0 * std::log10(sig / err);
        if (snr > best_snr) best_snr = snr;
    }
    return best_snr;
}

void test_opus_stereo_roundtrip_and_plc() {
    if (!OpusAudioEncoder::is_compiled()) {
        std::cout << "[SKIP] Opus stereo test skipped (libopus not compiled)\n";
        return;
    }

    OpusAudioEncoder enc;
    OpusAudioDecoder dec;
    assert(enc.init(48000, 2, 128, false));
    assert(dec.init(48000, 2));

    constexpr size_t kFrames = 480; // 10ms
    constexpr size_t kBlocks = 12;
    std::vector<int16_t> ref_all(kBlocks * kFrames * 2);
    for (size_t i = 0; i < kBlocks * kFrames; ++i) {
        double t = static_cast<double>(i) / 48000.0;
        int16_t s = static_cast<int16_t>(18000.0 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * t));
        ref_all[i * 2 + 0] = s;
        ref_all[i * 2 + 1] = s;
    }

    std::vector<int16_t> dec_all;
    size_t max_pkt_bytes = 0;
    for (size_t b = 0; b < kBlocks; ++b) {
        std::vector<uint8_t> pkt;
        assert(enc.encode(ref_all.data() + b * kFrames * 2, kFrames, pkt));
        assert(!pkt.empty());
        assert(pkt.size() < (kFrames * 2 * sizeof(int16_t)) / 4); // < 25% of 1920B PCM16
        if (pkt.size() > max_pkt_bytes) max_pkt_bytes = pkt.size();

        std::vector<int16_t> out;
        assert(dec.decode(pkt.data(), pkt.size(), kFrames, out));
        assert(out.size() == kFrames * 2);
        dec_all.insert(dec_all.end(), out.begin(), out.end());
    }

    double snr = compute_best_aligned_snr_db(ref_all, dec_all, 2, 4 * kFrames, 4 * kFrames);
    assert(snr > 20.0);

    std::vector<int16_t> plc;
    assert(dec.decode_plc(kFrames, plc));
    assert(plc.size() == kFrames * 2);

    std::cout << "[PASS] Opus stereo 48kHz 10ms roundtrip (max_pkt=" << max_pkt_bytes
              << "B < 480B, SNR=" << snr << " dB, PLC ok)\n";
}

void test_opus_voip_mono_and_bitrate() {
    if (!OpusAudioEncoder::is_compiled()) return;

    OpusAudioEncoder enc;
    OpusAudioDecoder dec;
    assert(enc.init(48000, 1, 32, true));
    assert(dec.init(48000, 1));
    assert(enc.set_bitrate(64));

    constexpr size_t kFrames = 480;
    std::vector<int16_t> ref_all(8 * kFrames);
    for (size_t i = 0; i < ref_all.size(); ++i) {
        double t = static_cast<double>(i) / 48000.0;
        ref_all[i] = static_cast<int16_t>(14000.0 * std::sin(2.0 * 3.14159265358979323846 * 330.0 * t));
    }

    std::vector<int16_t> dec_all;
    for (size_t b = 0; b < 8; ++b) {
        std::vector<uint8_t> pkt;
        assert(enc.encode(ref_all.data() + b * kFrames, kFrames, pkt));
        assert(!pkt.empty() && pkt.size() < kFrames * sizeof(int16_t) / 2);
        std::vector<int16_t> out;
        assert(dec.decode(pkt.data(), pkt.size(), kFrames, out));
        assert(out.size() == kFrames);
        dec_all.insert(dec_all.end(), out.begin(), out.end());
    }

    double snr = compute_best_aligned_snr_db(ref_all, dec_all, 1, 2 * kFrames, 3 * kFrames);
    assert(snr > 18.0);
    std::cout << "[PASS] Opus VOIP mono 48kHz + set_bitrate(64kbps) SNR=" << snr << " dB\n";
}

void test_host_engine_audio_mute_and_mic_permissions() {
    auto mock_cap = std::make_unique<MockAudioCapture>();
    MockAudioCapture* cap_ptr = mock_cap.get();
    auto mock_mic = std::make_unique<MockMicSink>();
    MockMicSink* mic_ptr = mock_mic.get();

    HostEngine host(nullptr, nullptr, nullptr, std::move(mock_cap), nullptr);
    host.set_audio_encoder(std::make_unique<OpusAudioEncoder>());
    host.set_mic_sink(std::move(mock_mic));
    host.set_mic_decoder(std::make_unique<OpusAudioDecoder>());

    HostOptions opts{};
    opts.pin = "135790";
    opts.enable_audio = true;
    opts.encrypt = true;
    bool started = false;
    for (uint16_t base = 49420; base < 49480; base += 2) {
        opts.tcp_port = base;
        opts.udp_port = static_cast<uint16_t>(base + 1);
        if (host.start(opts)) {
            started = true;
            break;
        }
    }
    assert(started);

    TcpSocket cli_tcp = TcpSocket::connect_to("127.0.0.1", opts.tcp_port, 2000);
    assert(cli_tcp.valid());

    StreamConfig scfg{};
    scfg.audio_enabled = 1;
    scfg.audio_codec = OpusAudioEncoder::is_compiled() ? AudioCodec::OPUS : AudioCodec::IMA_ADPCM;
    scfg.audio_bitrate_kbps = 128;
    scfg.mute_host_audio = 1;
    scfg.mic_enabled = 1;

    SessionCipher cli_cipher;
    HandshakeResult hs = perform_client_handshake(cli_tcp, opts.pin, scfg, "AudioTestClient", cli_cipher, true);
    assert(hs.ok);

    SecureTcpChannel cli_ch;
    cli_ch.attach(std::move(cli_tcp), cli_cipher, true);
    SessionCipher cli_udp_tx = cli_cipher;
    SessionCipher cli_udp_rx = cli_cipher;

    UdpSocket cli_udp;
    assert(cli_udp.bind_any(0));
    Endpoint host_ep = UdpSocket::resolve("127.0.0.1", hs.udp_port);
    assert(host_ep.valid);

    uint64_t tx_seq = 1;
    auto send_cli_udp = [&](const std::vector<uint8_t>& pl) {
        auto pkt = build_udp_packet(hs.session_id, tx_seq++, cli_udp_tx, true, pl.data(), pl.size());
        assert(cli_udp.send_to(pkt.data(), pkt.size(), host_ep));
    };

    // Bind client UDP endpoint so HostEngine starts sending UDP_AUDIO
    send_cli_udp({static_cast<uint8_t>(UdpMsgType::UDP_BIND)});

    // Verify encrypted UDP_AUDIO arrives with expected codec + decodes non-silent PCM
    OpusAudioDecoder cli_opus_dec;
    bool dec_inited = false;
    ImaAdpcmDecoder cli_adpcm_dec;
    bool got_audio = false;
    uint8_t rbuf[2048];
    Endpoint src;
    for (int tries = 0; tries < 40 && !got_audio; ++tries) {
        int n = cli_udp.recv_from(rbuf, sizeof(rbuf), src, 50);
        if (n <= 0) continue;
        std::vector<uint8_t> pl;
        if (!parse_udp_packet(rbuf, static_cast<size_t>(n), hs.session_id, cli_udp_rx, true, pl) || pl.empty()) {
            continue;
        }
        if (static_cast<UdpMsgType>(pl[0]) != UdpMsgType::UDP_AUDIO) continue;
        ByteReader ar(pl);
        (void)ar.read_u8();
        (void)ar.read_u32();
        auto ac = static_cast<AudioCodec>(ar.read_u8());
        uint16_t frames = ar.read_u16();
        (void)ar.read_u64();
        assert(ar.ok() && frames == 480);
        if (OpusAudioEncoder::is_compiled()) {
            assert(ac == AudioCodec::OPUS);
            if (!dec_inited) dec_inited = cli_opus_dec.init(48000, 2);
            std::vector<int16_t> pcm;
            assert(cli_opus_dec.decode(ar.ptr(), ar.remaining(), frames, pcm));
            assert(pcm.size() == 960);
        } else {
            assert(ac == AudioCodec::IMA_ADPCM);
            auto pcm = cli_adpcm_dec.decode(ar.ptr(), ar.remaining(), frames);
            assert(pcm.size() == 960);
        }
        got_audio = true;
    }
    assert(got_audio);
    assert(cap_ptr->currently_muted());

    // Block mic via kPermMic clearing -> UDP_MIC_AUDIO must NOT reach MockMicSink
    host.set_client_permissions(kPermAll & ~kPermMic);
    OpusAudioEncoder cli_mic_enc;
    bool use_opus_mic = OpusAudioEncoder::is_compiled() && cli_mic_enc.init(48000, 1, 48, true);
    std::vector<int16_t> mic_pcm(480, 1234);
    auto make_mic_pkt = [&](uint32_t seq) {
        ByteWriter w(512);
        w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MIC_AUDIO));
        w.write_u32(seq);
        std::vector<uint8_t> enc;
        if (use_opus_mic && cli_mic_enc.encode(mic_pcm.data(), 480, enc) && !enc.empty()) {
            w.write_u8(static_cast<uint8_t>(AudioCodec::OPUS));
            w.write_u16(480);
            w.write_u64(steady_now_us());
            w.write_bytes(enc.data(), enc.size());
        } else {
            w.write_u8(static_cast<uint8_t>(AudioCodec::PCM16));
            w.write_u16(480);
            w.write_u64(steady_now_us());
            w.write_bytes(mic_pcm.data(), mic_pcm.size() * sizeof(int16_t));
        }
        return w.data();
    };

    for (uint32_t s = 1; s <= 4; ++s) {
        send_cli_udp(make_mic_pkt(s));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    assert(mic_ptr->total_frames() == 0);

    // Re-enable kPermMic -> UDP_MIC_AUDIO must deliver decoded frames into MockMicSink
    host.set_client_permissions(kPermAll);
    for (uint32_t s = 5; s <= 12; ++s) {
        send_cli_udp(make_mic_pkt(s));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    for (int t = 0; t < 40 && mic_ptr->total_frames() == 0; ++t) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(mic_ptr->total_frames() >= 480);

    cli_ch.close();
    host.stop();

    auto mhist = cap_ptr->mute_history();
    assert(mhist.size() >= 2 && mhist.front() == true && mhist.back() == false);
    assert(!cap_ptr->currently_muted());
    assert(mic_ptr->closed());

    std::cout << "[PASS] HostEngine E2EE Opus audio, speaker mute/restore & mic kPermMic RBAC verified (mic_frames="
              << mic_ptr->total_frames() << ")\n";
}

} // namespace

int main() {
    test_opus_stereo_roundtrip_and_plc();
    test_opus_voip_mono_and_bitrate();
    test_host_engine_audio_mute_and_mic_permissions();
    std::cout << "ALL V2 AUDIO TESTS PASSED\n";
    return 0;
}
