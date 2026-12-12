#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../core/host_engine.hpp"
#include "../core/protocol.hpp"
#include "../core/relay.hpp"
#include "../core/session.hpp"
#include "../core/stun.hpp"
#include "../core/trust_store.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

using namespace novadesk;

namespace {

class RelayMockMicSink : public IMicSink {
public:
    bool init(uint32_t sample_rate, uint8_t channels) override {
        return sample_rate == 48000 && channels == 1;
    }

    bool write_frames(const int16_t*, size_t frame_count) override {
        frames_.fetch_add(frame_count, std::memory_order_relaxed);
        return true;
    }

    void close() override {}

    size_t frames() const { return frames_.load(std::memory_order_relaxed); }

private:
    std::atomic<size_t> frames_{0};
};

void test_relay_helpers_and_auth() {
    std::string host;
    uint16_t port = 0;
    assert(parse_host_port("relay.ragudesk.org", kRelayTcpPort, host, port));
    assert(host == "relay.ragudesk.org" && port == kRelayTcpPort);
    assert(parse_host_port("10.0.0.5:48123", kRelayTcpPort, host, port));
    assert(host == "10.0.0.5" && port == 48123);
    assert(!parse_host_port("", kRelayTcpPort, host, port));

    assert(normalize_remote_id("rd-a1b2-c3d4") == "A1B2C3D4");
    assert(normalize_remote_id("RD-A1B2-C3D4") == "A1B2C3D4");
    assert(normalize_remote_id("a1b2c3d4") == "A1B2C3D4");

    const uint8_t sample[5] = {1, 2, 3, 4, 5};
    auto wrapped = pack_relay_udp(0x0102030405060708ULL, sample, sizeof(sample));
    assert(wrapped.size() == 17);
    uint64_t tok = 0;
    const uint8_t* inner = nullptr;
    size_t inner_len = 0;
    assert(unpack_relay_udp(wrapped.data(), wrapped.size(), tok, inner, inner_len));
    assert(tok == 0x0102030405060708ULL && inner_len == 5 && std::memcmp(inner, sample, 5) == 0);

    RelayServer srv;
    RelayServer::Options ropts;
    ropts.tcp_port = 0;
    ropts.udp_port = 0;
    ropts.bind_ip = "127.0.0.1";
    ropts.auth_token = "correct_token";
    assert(srv.start(ropts));
    assert(srv.tcp_port() != 0 && srv.udp_port() != 0);

    UdpSocket cli_udp;
    assert(cli_udp.bind_any(0));
    auto bad = relay_connect_client("127.0.0.1", srv.tcp_port(), "RD-AAAA-BBBB", "wrong_token", cli_udp, 1000);
    assert(!bad.ok);

    srv.stop();
    std::cout << "[PASS] Relay helpers, ID normalization, UDP envelope & auth token rejection\n";
}

void test_relay_embedded_stun_and_nat_probe() {
    RelayServer s1;
    RelayServer s2;
    RelayServer::Options ropts;
    ropts.tcp_port = 0;
    ropts.udp_port = 0;
    ropts.bind_ip = "127.0.0.1";
    assert(s1.start(ropts));
    assert(s2.start(ropts));

    UdpSocket sock;
    assert(sock.bind_any(0));

    std::string pub_ip;
    uint16_t pub_port = 0;
    assert(stun_discover_public_endpoint(sock, "127.0.0.1", s1.udp_port(), pub_ip, pub_port, 1000));
    assert(pub_ip == "127.0.0.1" && pub_port == sock.local_port());
    assert(s1.stats().stun_responses >= 1);

    NatProbeResult cone = probe_nat_type(sock, "127.0.0.1", s1.udp_port(), "127.0.0.1", s2.udp_port(), 1000);
    assert(cone.ok && !cone.symmetric_nat);
    assert(cone.public_ip == "127.0.0.1" && cone.public_port == sock.local_port());

    UdpSocket mock_stun;
    assert(mock_stun.bind_any(0, true, false));
    uint16_t mock_port = mock_stun.local_port();
    std::thread mock_th([&]() {
        uint8_t rbuf[512]{};
        Endpoint src;
        for (int tries = 0; tries < 20; ++tries) {
            int n = mock_stun.recv_from(rbuf, sizeof(rbuf), src, 100);
            if (n >= 20) {
                std::array<uint8_t, 12> txid{};
                if (parse_stun_binding_request(rbuf, static_cast<size_t>(n), txid)) {
                    auto resp = build_stun_binding_response(txid, "203.0.113.9", 54321);
                    mock_stun.send_to(resp.data(), resp.size(), src);
                    break;
                }
            }
        }
    });

    NatProbeResult sym = probe_nat_type(sock, "127.0.0.1", s1.udp_port(), "127.0.0.1", mock_port, 1000);
    if (mock_th.joinable()) mock_th.join();
    assert(sym.ok && sym.symmetric_nat);

    s1.stop();
    s2.stop();
    std::cout << "[PASS] Relay embedded STUN reflector + Cone vs Symmetric NAT probe verified\n";
}

void test_end_to_end_wan_relay_session() {
    auto t_start = std::chrono::steady_clock::now();

    RelayServer relay;
    RelayServer::Options ropts;
    ropts.tcp_port = 0;
    ropts.udp_port = 0;
    ropts.bind_ip = "127.0.0.1";
    ropts.auth_token = "v2secret";
    assert(relay.start(ropts));

    auto mock_mic = std::make_unique<RelayMockMicSink>();
    RelayMockMicSink* mic_ptr = mock_mic.get();

    HostEngine host(nullptr, nullptr, nullptr, nullptr, nullptr);
    host.set_mic_sink(std::move(mock_mic));

    HostOptions hopts{};
    hopts.pin = generate_random_pin();
    hopts.enable_audio = false;
    hopts.encrypt = true;
    hopts.relay_server = "127.0.0.1";
    hopts.relay_port = relay.tcp_port();
    hopts.relay_token = "v2secret";
    bool started = false;
    for (uint16_t base = 49500; base < 49560; base += 2) {
        hopts.tcp_port = base;
        hopts.udp_port = static_cast<uint16_t>(base + 1);
        if (host.start(hopts)) {
            started = true;
            break;
        }
    }
    assert(started);

    for (int i = 0; i < 60 && (relay.stats().registered_hosts == 0 || relay.stats().stun_responses == 0); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    assert(relay.stats().registered_hosts == 1);
    assert(relay.stats().stun_responses >= 1);

    std::string target_rid = format_remote_id(load_or_create_host_id());

    // Count new audio samples for each check. Frames from a previous
    // connection must never satisfy the current media assertion.
    auto check_mic = [&](auto&& send, uint32_t first_seq) {
        const auto before = mic_ptr->frames();
        const std::vector<int16_t> pcm(480, 1000);
        for (uint32_t i = 0; i < 3; ++i) {
            ByteWriter mw;
            mw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MIC_AUDIO));
            mw.write_u32(first_seq + i);
            mw.write_u8(static_cast<uint8_t>(AudioCodec::PCM16));
            mw.write_u16(480);
            mw.write_u64(steady_now_us());
            mw.write_bytes(pcm.data(), pcm.size() * sizeof(int16_t));
            send(mw.data());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        for (int i = 0; i < 60 && mic_ptr->frames() == before; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        assert(mic_ptr->frames() >= before + pcm.size());
    };

    // 1. Direct P2P UDP Hole-Punching (force_relay = false)
    {
        UdpSocket cli_udp;
        assert(cli_udp.bind_any(0));
        auto rres = relay_connect_client("127.0.0.1", relay.tcp_port(), target_rid, "v2secret", cli_udp, 4000, false);
        assert(rres.ok && rres.tcp_sock.valid() && rres.bridge_token != 0);
        assert(!rres.udp_is_relayed);
        assert(rres.udp_ep.valid);

        StreamConfig scfg{};
        scfg.audio_enabled = 0;
        scfg.mic_enabled = 1;
        SessionCipher cli_cipher;
        HandshakeResult hs = perform_client_handshake(rres.tcp_sock, hopts.pin, scfg, "RelayClientP2P", cli_cipher, true);
        assert(hs.ok);

        SecureTcpChannel cli_ch;
        cli_ch.attach(std::move(rres.tcp_sock), cli_cipher, true);

        SessionCipher udp_tx = cli_cipher;
        uint64_t seq = 1;
        auto send_p2p_udp = [&](const std::vector<uint8_t>& inner) {
            auto enc = build_udp_packet(hs.session_id, seq++, udp_tx, true, inner.data(), inner.size());
            const bool sent = cli_udp.send_to(enc.data(), enc.size(), rres.udp_ep);
            assert(sent);
        };

        send_p2p_udp({static_cast<uint8_t>(UdpMsgType::UDP_BIND)});
        check_mic(send_p2p_udp, 1);
        assert(relay.stats().udp_packets_relayed == 0);
        cli_ch.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }

    // 2. Symmetric NAT / CGNAT Relay Fallback (force_relay = true)
    {
        UdpSocket cli_udp2;
        assert(cli_udp2.bind_any(0));
        auto rres2 = relay_connect_client("127.0.0.1", relay.tcp_port(), target_rid, "v2secret", cli_udp2, 4000, true);
        assert(rres2.ok && rres2.tcp_sock.valid() && rres2.bridge_token != 0);
        assert(rres2.udp_is_relayed);

        StreamConfig scfg{};
        scfg.audio_enabled = 0;
        scfg.mic_enabled = 1;
        SessionCipher cli_cipher;
        HandshakeResult hs = perform_client_handshake(rres2.tcp_sock, hopts.pin, scfg, "RelayClientCGNAT", cli_cipher, true);
        assert(hs.ok);

        SecureTcpChannel cli_ch;
        cli_ch.attach(std::move(rres2.tcp_sock), cli_cipher, true);

        Endpoint relay_udp_ep = UdpSocket::resolve("127.0.0.1", relay.udp_port());
        assert(relay_udp_ep.valid);
        SessionCipher udp_tx = cli_cipher;
        uint64_t seq = 1;
        auto send_via_relay_udp = [&](const std::vector<uint8_t>& inner) {
            auto enc = build_udp_packet(hs.session_id, seq++, udp_tx, true, inner.data(), inner.size());
            auto wrapped = pack_relay_udp(rres2.bridge_token, enc.data(), enc.size());
            const bool sent = cli_udp2.send_to(wrapped.data(), wrapped.size(), relay_udp_ep);
            assert(sent);
        };

        send_via_relay_udp({static_cast<uint8_t>(UdpMsgType::UDP_BIND)});
        check_mic(send_via_relay_udp, 1);

        // A failed connection must leave the original TCP and media channels intact.
        auto expect_rejection = [&](TcpSocket candidate) {
            assert(candidate.valid());
            SessionCipher unused;
            std::string other_pin = hopts.pin;
            other_pin[0] = other_pin[0] == '0' ? '1' : '0';
            auto result = perform_client_handshake(candidate, other_pin, scfg, "Other", unused);
            assert(!result.ok && result.error == "Invalid PIN");
            assert(host.stats().client_connected);
        };
        expect_rejection(TcpSocket::connect_to("127.0.0.1", hopts.tcp_port, 2000));
        UdpSocket other_udp;
        const bool bound = other_udp.bind_any(0);
        assert(bound);
        auto other = relay_connect_client("127.0.0.1", relay.tcp_port(), target_rid,
                                          ropts.auth_token, other_udp, 4000, true);
        assert(other.ok);
        expect_rejection(std::move(other.tcp_sock));

        // Verify the previously connected client still receives a reply.
        const bool sent = cli_ch.send_msg(TcpMsgType::DIAGNOSTICS_REQ);
        assert(sent);
        bool got_diag = false;
        for (int tries = 0; tries < 20 && !got_diag; ++tries) {
            TcpMsgType mtype{};
            std::vector<uint8_t> pl;
            uint8_t fl = 0;
            const bool received = cli_ch.recv_msg(mtype, pl, fl, 2000);
            assert(received);
            if (mtype == TcpMsgType::DIAGNOSTICS_RESP) {
                ByteReader dr(pl);
                std::string json = dr.read_str32();
                assert(dr.ok());
                assert(json.find("\"version\":\"2.0.0\"") != std::string::npos);
                assert(json.find("\"permissions\"") != std::string::npos);
                got_diag = true;
            }
        }
        assert(got_diag);

        check_mic(send_via_relay_udp, 4);
        assert(relay.stats().tcp_bridges >= 2);
        assert(relay.stats().udp_packets_relayed >= 1);

        // A valid LAN connection can still replace the relayed session.
        auto next = TcpSocket::connect_to("127.0.0.1", hopts.tcp_port, 2000);
        SessionCipher next_cipher;
        auto accepted = perform_client_handshake(next, hopts.pin, scfg, "Next", next_cipher);
        assert(accepted.ok);
        SecureTcpChannel next_channel;
        next_channel.attach(std::move(next), next_cipher, true);
        const bool queried = next_channel.send_msg(TcpMsgType::DIAGNOSTICS_REQ);
        TcpMsgType reply{};
        std::vector<uint8_t> data;
        uint8_t flags = 0;
        const bool answered = next_channel.recv_msg(reply, data, flags, 2000);
        assert(queried && answered && reply == TcpMsgType::DIAGNOSTICS_RESP);
        assert(host.stats().client_addr.find("Next") != std::string::npos);
        std::cout << "[PASS] LAN and relay rejections preserve the session until a valid handoff\n";
        cli_ch.close();
    }

    host.stop();
    relay.stop();

    double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_start).count();
    assert(elapsed_ms < 10000.0);
    std::cout << "[PASS] End-to-end Zero-Knowledge Relay P2P Hole-Punch + CGNAT UDP fallback + DIAGNOSTICS_RESP in "
              << elapsed_ms << " ms\n";
}

} // namespace

int main() {
    test_relay_helpers_and_auth();
    test_relay_embedded_stun_and_nat_probe();
    test_end_to_end_wan_relay_session();
    std::cout << "ALL V2 RELAY TESTS PASSED\n";
    return 0;
}
