#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "ffmpeg_encoder.hpp"
#include "linux_backend.hpp"
#include "linux_gamepad_host.hpp"
#include "pulse_audio.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>

namespace {
std::atomic<bool> g_quit{false};
void on_signal(int) {
    g_quit = true;
}
} // namespace

int main(int argc, char** argv) {
    novadesk::HostOptions opts;
    opts.os_name = "linux";

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--pin" && i + 1 < argc) {
            std::string p = argv[++i];
            if (p != "random") opts.pin = p;
        } else if (arg == "--port" && i + 1 < argc) {
            opts.tcp_port = static_cast<uint16_t>(std::atoi(argv[++i]));
            opts.udp_port = static_cast<uint16_t>(opts.tcp_port + 1);
        } else if (arg == "--fps" && i + 1 < argc) {
            opts.default_fps = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--bitrate" && i + 1 < argc) {
            opts.default_bitrate_kbps = static_cast<uint32_t>(std::atoi(argv[++i]) * 1000);
        } else if (arg == "--display" && i + 1 < argc) {
            opts.display_index = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--res" && i + 1 < argc) {
            std::string rs = argv[++i];
            size_t x = rs.find('x');
            if (x != std::string::npos) {
                int w = std::atoi(rs.substr(0, x).c_str());
                int h = std::atoi(rs.substr(x + 1).c_str());
                if (w > 0 && h > 0) {
                    opts.override_width = static_cast<uint16_t>(w);
                    opts.override_height = static_cast<uint16_t>(h);
                    novadesk::sanitize_stream_resolution(opts.override_width, opts.override_height);
                }
            }
        } else if (arg == "--codec" && i + 1 < argc) {
            std::string c = argv[++i];
            if (c == "hevc") opts.default_codec = novadesk::VideoCodec::HEVC;
            else if (c == "x264") {
                opts.default_codec = novadesk::VideoCodec::H264;
                opts.prefer_hw = false;
            } else {
                opts.default_codec = novadesk::VideoCodec::H264;
            }
        } else if (arg == "--virtual-display" || arg == "--virtual-solo") {
            opts.virtual_display_mode = 2;
        } else if (arg == "--virtual-extend") {
            opts.virtual_display_mode = 1;
        } else if (arg == "--no-virtual-display") {
            opts.virtual_display_mode = 0;
        } else if (arg == "--no-audio") {
            opts.enable_audio = false;
        } else if (arg == "--no-encrypt") {
            opts.encrypt = false;
        } else if (arg == "--backend" && i + 1 < argc) {
            std::string b = argv[++i];
            if (b == "x11" || b == "wayland") {
                setenv("RAGUDESK_BACKEND", b.c_str(), 1);
            } else if (b == "auto") {
                unsetenv("RAGUDESK_BACKEND");
            }
        } else if (arg == "-h" || arg == "--help") {
            std::cout << "RaguDesk v1.2 Linux Host (X11 + Wayland Native)\n"
                      << "Usage: ragudesk-host [--backend auto|x11|wayland] [--pin <6digits|random>] [--port 47989] "
                      << "[--fps 60] [--bitrate 15] [--codec h264|hevc|x264] [--display 0] "
                      << "[--res <WxH>] [--virtual-solo|--virtual-extend|--no-virtual-display] [--no-audio]\n";
            return 0;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    auto backend = novadesk::create_linux_host_backend(false);
    auto enc = std::make_unique<novadesk::FFmpegVideoEncoder>();
    auto aud = std::make_unique<novadesk::PulseAudioCapture>();

    auto disps = backend.capture->list_displays();
    novadesk::HostEngine engine(std::move(backend.capture), std::move(enc),
                                std::move(backend.input), std::move(aud),
                                std::move(backend.clipboard));
    engine.on_log = [](const std::string& m) {
        std::cout << "[RaguDesk-Host] " << m << std::endl;
    };
    auto gamepad = std::make_unique<novadesk::LinuxGamepadHost>();
    gamepad->set_log_callback([](const std::string& m) {
        std::cout << "[RaguDesk-Gamepad] " << m << std::endl;
    });
    engine.set_gamepad_host(std::move(gamepad));

    if (!engine.start(opts)) {
        std::cerr << "Failed to start RaguDesk Host\n";
        return 1;
    }

    auto ips = novadesk::get_local_lan_ips();
    std::cout << "\n=============================================\n"
              << "  RaguDesk v1.2 Host Ready (Zero-WebView Native)\n"
              << "=============================================\n"
              << "  Hostname : " << novadesk::get_local_hostname() << "\n"
              << "  Backend  : " << backend.label << "\n"
              << "  LAN IP   : " << (ips.empty() ? "127.0.0.1" : ips[0]) << "\n"
              << "  TCP/UDP  : " << opts.tcp_port << " / " << opts.udp_port << "\n"
              << "  PIN      : " << engine.pin() << "\n"
              << "  Displays : " << disps.size() << " ("
              << (disps.empty() ? 0 : disps[0].width) << "x"
              << (disps.empty() ? 0 : disps[0].height) << ")\n"
              << "  Virtual  : "
              << (opts.virtual_display_mode == 2 ? "Solo (Hide Physical)"
                  : (opts.virtual_display_mode == 1 ? "Extend (Dedicated Virtual Output)" : "Disabled (Physical)"))
              << "\n"
              << "  Security : " << (opts.encrypt ? "X25519 + ChaCha20-Poly1305" : "Disabled") << "\n"
              << "=============================================\n"
              << "Press Ctrl+C to stop.\n" << std::endl;

    auto last_stat = std::chrono::steady_clock::now();
    while (!g_quit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        auto now = std::chrono::steady_clock::now();
        if (now - last_stat >= std::chrono::seconds(5)) {
            last_stat = now;
            auto st = engine.stats();
            if (st.client_connected) {
                std::cout << "[Stats] client=" << st.client_addr
                          << " fps=" << st.current_fps
                          << " cap=" << (st.capture_us / 1000.0) << "ms"
                          << " enc=" << (st.encode_us / 1000.0) << "ms"
                          << " bitrate=" << (st.bitrate_kbps / 1000.0) << "Mbps"
                          << " retr=" << st.packet_retransmits
                          << " (" << st.encoder_name << ")" << std::endl;
            }
        }
    }

    engine.stop();
    return 0;
}
