#include "../core/relay.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

namespace {
std::atomic<bool> g_quit{false};
void on_signal(int) {
    g_quit = true;
}
} // namespace

int main(int argc, char** argv) {
    novadesk::RelayServer::Options opts;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--tcp-port" && i + 1 < argc) {
            opts.tcp_port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--udp-port" && i + 1 < argc) {
            opts.udp_port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--bind" && i + 1 < argc) {
            opts.bind_ip = argv[++i];
        } else if (arg == "--token" && i + 1 < argc) {
            opts.auth_token = argv[++i];
        } else if (arg == "--max-hosts" && i + 1 < argc) {
            opts.max_hosts = static_cast<size_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--verbose" || arg == "-v") {
            opts.verbose = true;
        } else if (arg == "-h" || arg == "--help") {
            std::cout << "RaguDesk v2.0 Zero-Knowledge WAN Relay & Rendezvous Server\n"
                      << "Usage: ragudesk-relay [--bind 0.0.0.0] [--tcp-port 47998] [--udp-port 47999]\n"
                      << "                      [--token <secret>] [--max-hosts 1024] [--verbose]\n"
                      << "Note: All traffic inside TCP/UDP bridges remains X25519 + ChaCha20-Poly1305 encrypted;\n"
                      << "      the relay sees only Remote IDs, bridge tokens, and opaque encrypted ciphertext.\n";
            return 0;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    novadesk::RelayServer server;
    if (!server.start(opts)) {
        std::cerr << "[RaguDesk-Relay] Failed to bind TCP :" << opts.tcp_port
                  << " / UDP :" << opts.udp_port << "\n";
        return 1;
    }

    std::cout << "[RaguDesk-Relay] Listening on " << opts.bind_ip
              << " (TCP=" << server.tcp_port() << ", UDP=" << server.udp_port()
              << ", auth=" << (opts.auth_token.empty() ? "open" : "token") << ")\n";

    auto last_log = std::chrono::steady_clock::now();
    while (!g_quit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        auto now = std::chrono::steady_clock::now();
        if (opts.verbose && now - last_log >= std::chrono::seconds(30)) {
            last_log = now;
            auto st = server.stats();
            std::cout << "[RaguDesk-Relay] hosts=" << st.registered_hosts
                      << " lookups=" << st.lookups
                      << " bridges=" << st.tcp_bridges
                      << " udp_relayed=" << st.udp_packets_relayed << "\n";
        }
    }

    std::cout << "\n[RaguDesk-Relay] Shutting down cleanly...\n";
    server.stop();
    return 0;
}
