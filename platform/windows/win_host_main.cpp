#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/relay.hpp"
#include "../common/opus_codec.hpp"
#include "win_clipboard.hpp"
#include "win_dxgi_capture.hpp"
#include "win_gamepad_host.hpp"
#include "win_input.hpp"
#include "win_mf_encoder.hpp"
#include "win_wasapi_audio.hpp"

#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_quit{false};

BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_quit = true;
            return TRUE;
        default:
            return FALSE;
    }
}

void print_help() {
    std::cout << "RaguDesk 2.0 Windows Native Host (DXGI + Media Foundation + WASAPI + WAN Relay)\n"
              << "Usage: ragudesk-host [options]\n"
              << "  --probe                 Probe DXGI displays, VDD, MF encoders, Vulkan & gamepads\n"
              << "  --pin <6digits|random>  Set host PIN (default: persistent saved PIN)\n"
              << "  --port <port>           Control TCP port (default 47989, UDP = port+1)\n"
              << "  --fps <30..144>         Target FPS (default 60)\n"
              << "  --bitrate <Mbps>        Target bitrate in Mbps (default 15)\n"
              << "  --codec <h264|hevc|av1|sw> Video codec (default h264; sw forces software MFT)\n"
              << "  --relay <host[:port]>   Register on Zero-Knowledge WAN relay\n"
              << "  --relay-token <secret>  Relay server authentication token\n"
              << "  --display <idx>         Monitor index (default 0)\n"
              << "  --res <WxH>             Override capture resolution (e.g. 1920x1080)\n"
              << "  --no-audio              Disable WASAPI loopback audio\n"
              << "  --no-encrypt            Disable X25519 + ChaCha20-Poly1305 encryption\n"
              << "  -h, --help              Show this help\n";
}

int run_probe() {
    novadesk::WinDxgiCapture cap;
    auto disps = cap.list_displays();
    auto vdd = novadesk::WinDxgiCapture::query_vdd_status();
    auto mf_encs = novadesk::probe_win_mf_encoders();
    std::string vk_info;
    (void)novadesk::probe_win_vulkan_runtime(vk_info);
    auto drv = novadesk::WinGamepadHost::query_driver_status();
    novadesk::WinDualSenseHapticAudio ds_haptic;
    bool ds_open = ds_haptic.open("");
    std::string ds_dev = ds_haptic.device_name();
    ds_haptic.close();

    auto codec_str = [](novadesk::VideoCodec c) -> const char* {
        if (c == novadesk::VideoCodec::HEVC) return "HEVC";
        if (c == novadesk::VideoCodec::AV1) return "AV1";
        return "H264";
    };

    std::cout << "=== RaguDesk v2.0 Windows Host Probe ===\n";
    std::cout << "OS            : Windows x64 (DXGI + Media Foundation + WASAPI)\n";
    std::cout << "Vulkan Runtime: " << vk_info << "\n";
    std::cout << "VDD Driver    : " << (vdd.detected ? (vdd.driver_name + " (display=" + std::to_string(vdd.display_index) + ")") : "none") << "\n";
    std::cout << "Gamepads      : usbip-win2=" << (drv.usbip_win2_installed ? "Installed" : "Missing")
              << " | ViGEmBus=" << (drv.vigem_installed ? "Installed" : "Missing") << "\n";
    std::cout << "DualSense 4ch : " << (ds_open ? ds_dev : "not attached") << "\n";
    std::cout << "Displays      : " << disps.size() << "\n";
    for (size_t i = 0; i < disps.size(); ++i) {
        std::cout << "  [" << i << "] " << disps[i].name << " " << disps[i].width << "x" << disps[i].height
                  << "@" << disps[i].refresh_hz << "Hz" << (disps[i].is_primary ? " (primary)" : "") << "\n";
    }
    std::cout << "Media Foundation Encoders (" << mf_encs.size() << "):\n";
    for (const auto& e : mf_encs) {
        std::cout << "  - " << e.name << " [" << codec_str(e.codec) << ", "
                  << (e.hardware ? "HW" : "SW") << "] : " << (e.ready ? "READY" : "unavailable") << "\n";
    }
    std::cout << "========================================\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool com_init = SUCCEEDED(com_hr);

    novadesk::HostOptions opts;
    opts.os_name = "windows";
    opts.virtual_display_mode = 0;

    bool probe_only = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--probe") {
            probe_only = true;
        } else if (arg == "--pin" && i + 1 < argc) {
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
            if (c == "hevc") {
                opts.default_codec = novadesk::VideoCodec::HEVC;
            } else if (c == "av1") {
                opts.default_codec = novadesk::VideoCodec::AV1;
            } else if (c == "sw" || c == "x264") {
                opts.default_codec = novadesk::VideoCodec::H264;
                opts.prefer_hw = false;
            } else {
                opts.default_codec = novadesk::VideoCodec::H264;
            }
        } else if (arg == "--relay" && i + 1 < argc) {
            novadesk::parse_host_port(argv[++i], novadesk::kRelayTcpPort, opts.relay_server, opts.relay_port);
        } else if (arg == "--relay-token" && i + 1 < argc) {
            opts.relay_token = argv[++i];
        } else if (arg == "--no-audio") {
            opts.enable_audio = false;
        } else if (arg == "--no-encrypt") {
            opts.encrypt = false;
        } else if (arg == "-h" || arg == "--help") {
            print_help();
            if (com_init) CoUninitialize();
            return 0;
        }
    }

    if (probe_only) {
        int rc = run_probe();
        if (com_init) CoUninitialize();
        return rc;
    }

    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    auto cap = std::make_unique<novadesk::WinDxgiCapture>();
    auto enc = std::make_unique<novadesk::WinMfEncoder>();
    auto inp = std::make_unique<novadesk::WinInputInjector>();
    auto aud = std::make_unique<novadesk::WinWasapiCapture>();
    auto clip = std::make_unique<novadesk::WinClipboard>();

    auto disps = cap->list_displays();
    novadesk::HostEngine engine(std::move(cap), std::move(enc),
                                std::move(inp), std::move(aud),
                                std::move(clip));
    engine.set_audio_encoder(std::make_unique<novadesk::OpusAudioEncoder>());
    engine.on_log = [](const std::string& m) {
        std::cout << "[RaguDesk-Host] " << m << std::endl;
    };

    auto gamepad = std::make_unique<novadesk::WinGamepadHost>();
    gamepad->set_log_callback([](const std::string& m) {
        std::cout << "[RaguDesk-Gamepad] " << m << std::endl;
    });
    engine.set_gamepad_host(std::move(gamepad));

    if (!engine.start(opts)) {
        std::cerr << "Failed to start RaguDesk Windows Host\n";
        if (com_init) CoUninitialize();
        return 1;
    }

    auto ips = novadesk::get_local_lan_ips();
    auto drv = novadesk::WinGamepadHost::query_driver_status();
    std::cout << "\n=============================================\n"
              << "  RaguDesk 2.0 Windows Host Ready (Native)\n"
              << "=============================================\n"
              << "  Hostname : " << novadesk::get_local_hostname() << "\n"
              << "  LAN IP   : " << (ips.empty() ? "127.0.0.1" : ips[0]) << "\n"
              << "  TCP/UDP  : " << opts.tcp_port << " / " << opts.udp_port << "\n"
              << "  PIN      : " << engine.pin() << "\n"
              << "  Displays : " << disps.size() << " ("
              << (disps.empty() ? 0 : disps[0].width) << "x"
              << (disps.empty() ? 0 : disps[0].height) << ")\n"
              << "  Gamepad  : usbip-win2=" << (drv.usbip_win2_installed ? "Installed" : "Missing")
              << " | ViGEmBus=" << (drv.vigem_installed ? "Installed" : "Missing") << "\n"
              << "  Security : " << (opts.encrypt ? "X25519 + ChaCha20-Poly1305" : "Disabled") << "\n"
              << "=============================================\n"
              << "Press Ctrl+C to stop.\n" << std::endl;

    auto last_stat = std::chrono::steady_clock::now();
    while (!g_quit.load()) {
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
    if (com_init) CoUninitialize();
    return 0;
}
