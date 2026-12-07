#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "../common/opus_codec.hpp"
#include "ffmpeg_encoder.hpp"
#include "linux_backend.hpp"
#include "linux_gamepad_host.hpp"
#include "pulse_audio.hpp"
#include "vulkan_dmabuf.hpp"
#include "wayland_capture.hpp"
#include "wayland_portal.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/utsname.h>
#include <thread>
#include <unistd.h>

namespace {
std::atomic<bool> g_quit{false};
void on_signal(int) {
    g_quit = true;
}

const char* env_or_none(const char* name) {
    const char* v = std::getenv(name);
    return (v && *v) ? v : "(unset)";
}

std::string read_os_pretty_name() {
    std::ifstream in("/etc/os-release");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            std::string val = line.substr(12);
            if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
                val = val.substr(1, val.size() - 2);
            }
            return val;
        }
    }
    return "Linux (unknown distro)";
}

bool cmd_exists(const char* bin) {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::stringstream ss(path);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) continue;
        std::string full = dir + "/" + bin;
        if (::access(full.c_str(), X_OK) == 0) return true;
    }
    return false;
}

std::string format_bitmask_sources(uint32_t mask) {
    if (mask == 0) return "none";
    std::string out;
    if (mask & 1u) out += "MONITOR";
    if (mask & 2u) { if (!out.empty()) out += "|"; out += "WINDOW"; }
    if (mask & 4u) { if (!out.empty()) out += "|"; out += "VIRTUAL"; }
    return out.empty() ? std::to_string(mask) : out;
}

std::string format_bitmask_cursors(uint32_t mask) {
    if (mask == 0) return "none";
    std::string out;
    if (mask & 1u) out += "HIDDEN";
    if (mask & 2u) { if (!out.empty()) out += "|"; out += "EMBEDDED"; }
    if (mask & 4u) { if (!out.empty()) out += "|"; out += "METADATA"; }
    return out.empty() ? std::to_string(mask) : out;
}

int run_host_probe() {
    struct utsname u{};
    ::uname(&u);
    bool on_wayland = (novadesk::detect_linux_display_backend() == novadesk::LinuxDisplayBackend::Wayland);

    std::cout << "=== RaguDesk Host Probe ===\n";
    std::cout << "OS / Distro   : " << read_os_pretty_name() << "\n";
    std::cout << "Kernel / Arch : " << u.sysname << " " << u.release << " (" << u.machine << ")\n";
    std::cout << "Session       : " << (on_wayland ? "Wayland" : "X11")
              << " (XDG_SESSION_TYPE=" << env_or_none("XDG_SESSION_TYPE")
              << ", WAYLAND_DISPLAY=" << env_or_none("WAYLAND_DISPLAY")
              << ", DISPLAY=" << env_or_none("DISPLAY") << ")\n";
    std::cout << "Desktop       : " << env_or_none("XDG_CURRENT_DESKTOP")
              << " (family=" << novadesk::detect_wayland_desktop_family() << ")\n";

    auto portal = novadesk::probe_wayland_portal_info();
    std::cout << "Portal D-Bus  : " << (portal.dbus_connected ? "connected" : "unavailable");
    if (portal.portal_present) {
        std::cout << " | RemoteDesktop v" << portal.remotedesktop_version
                  << " | ScreenCast v" << portal.screencast_version
                  << " | Sources=" << format_bitmask_sources(portal.available_source_types)
                  << " | Cursors=" << format_bitmask_cursors(portal.available_cursor_modes)
                  << " | restore_token=" << (portal.has_restore_token ? "present" : "none");
    } else if (!portal.error.empty()) {
        std::cout << " (" << portal.error << ")";
    }
    std::cout << "\n";

    auto nodes = novadesk::enumerate_vaapi_render_nodes();
    std::cout << "GPU / DRI     : /dev/nvidia0=" << (::access("/dev/nvidia0", F_OK) == 0 ? "present" : "none")
              << " | VAAPI nodes=";
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (i > 0) std::cout << ", ";
        bool exists = (::access(nodes[i].c_str(), F_OK) == 0);
        bool rw = (::access(nodes[i].c_str(), R_OK | W_OK) == 0);
        std::cout << nodes[i] << "(" << (exists ? (rw ? "rw" : "no-perm") : "missing") << ")";
    }
    std::cout << "\n";

    auto vk = novadesk::probe_vulkan_gpu();
    std::cout << "Vulkan Video  : ";
    if (vk.vulkan_available) {
        std::cout << vk.device_name << " (idx=" << vk.hw_device_index << ")"
                  << " | Enc[h264=" << (vk.has_encode_h264 ? "yes" : "no")
                  << ",hevc=" << (vk.has_encode_hevc ? "yes" : "no")
                  << ",av1=" << (vk.has_encode_av1 ? "yes" : "no")
                  << ",intra=" << (vk.has_encode_intra_refresh ? "yes" : "no") << "]"
                  << " | Dec[h264=" << (vk.has_decode_h264 ? "yes" : "no")
                  << ",hevc=" << (vk.has_decode_hevc ? "yes" : "no")
                  << ",av1=" << (vk.has_decode_av1 ? "yes" : "no") << "]"
                  << " | DMA-BUF=" << ((vk.has_dmabuf_import && vk.has_drm_modifier) ? "ready" : "partial/none");
    } else {
        std::cout << "unavailable (" << vk.detail << ")";
    }
    std::cout << "\n";

    std::cout << "Input / Clip  : /dev/uinput=" << (::access("/dev/uinput", R_OK | W_OK) == 0 ? "rw" : "denied")
              << " | /dev/uhid=" << (::access("/dev/uhid", R_OK | W_OK) == 0 ? "rw" : "denied")
              << " | wl-copy=" << (cmd_exists("wl-copy") ? "yes" : "no") << "\n";

    if (on_wayland) {
        auto outs = novadesk::probe_wayland_output_details();
        std::cout << "Displays      : " << outs.size() << " Wayland output(s)\n";
        for (size_t i = 0; i < outs.size(); ++i) {
            const auto& o = outs[i];
            std::cout << "  [" << i << "] " << (o.name.empty() ? "unknown" : o.name)
                      << " pos=(" << o.x << "," << o.y << ")"
                      << " logical=" << o.logical_w << "x" << o.logical_h
                      << " physical=" << o.physical_w << "x" << o.physical_h
                      << "@" << o.refresh_hz << "Hz"
                      << " scale=" << o.scale_pct << "%\n";
        }
    }

    auto probes = novadesk::probe_linux_encoders(1280, 720, 60);
    std::cout << "Encoders (cascade test @ 1280x720):\n";
    for (const auto& p : probes) {
        std::cout << "  - " << p.name
                  << (p.is_hardware ? " [HW]" : " [SW]")
                  << " : " << (p.init_ok ? "READY" : "unavailable")
                  << " (" << p.detail << ")\n";
    }

    {
        novadesk::FFmpegVideoEncoder auto_h264;
        std::string h264_win = auto_h264.init(1280, 720, 60, 15000, novadesk::VideoCodec::H264, true)
                                   ? auto_h264.name() : "NONE";
        novadesk::FFmpegVideoEncoder auto_hevc;
        std::string hevc_win = auto_hevc.init(1280, 720, 60, 15000, novadesk::VideoCodec::HEVC, true)
                                   ? auto_hevc.name() : "NONE";
        novadesk::FFmpegVideoEncoder auto_av1;
        std::string av1_win = auto_av1.init(1280, 720, 60, 15000, novadesk::VideoCodec::AV1, true)
                                  ? (auto_av1.name() + (auto_av1.codec() == novadesk::VideoCodec::AV1 ? "" : " (fallback)"))
                                  : "NONE";
        std::cout << "Cascade Pick  : H264=" << h264_win
                  << " | HEVC=" << hevc_win
                  << " | AV1=" << av1_win << "\n";
    }
    std::cout << "===========================\n";
    return 0;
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
            else if (c == "av1") opts.default_codec = novadesk::VideoCodec::AV1;
            else if (c == "x264") {
                opts.default_codec = novadesk::VideoCodec::H264;
                opts.prefer_hw = false;
                opts.encoder_pref = novadesk::EncoderBackendPref::SOFTWARE;
            } else {
                opts.default_codec = novadesk::VideoCodec::H264;
            }
        } else if (arg == "--encoder" && i + 1 < argc) {
            std::string e = argv[++i];
            if (e == "vulkan") opts.encoder_pref = novadesk::EncoderBackendPref::VULKAN;
            else if (e == "nvenc") opts.encoder_pref = novadesk::EncoderBackendPref::NVENC;
            else if (e == "vaapi") opts.encoder_pref = novadesk::EncoderBackendPref::VAAPI;
            else if (e == "sw" || e == "software" || e == "x264") {
                opts.encoder_pref = novadesk::EncoderBackendPref::SOFTWARE;
                opts.prefer_hw = false;
            } else {
                opts.encoder_pref = novadesk::EncoderBackendPref::AUTO;
            }
        } else if (arg == "--chroma" && i + 1 < argc) {
            std::string ch = argv[++i];
            opts.chroma = (ch == "444") ? novadesk::ChromaFormat::YUV444 : novadesk::ChromaFormat::YUV420;
        } else if (arg == "--hdr") {
            opts.color_depth = novadesk::ColorDepth::BIT10_HDR;
        } else if (arg == "--rc" && i + 1 < argc) {
            std::string rc = argv[++i];
            if (rc == "vbr") opts.rc_mode = novadesk::RateControlMode::VBR;
            else if (rc == "cqp") opts.rc_mode = novadesk::RateControlMode::CQP;
            else opts.rc_mode = novadesk::RateControlMode::CBR;
        } else if (arg == "--intra-refresh") {
            opts.intra_refresh = true;
        } else if (arg == "--fec" && i + 1 < argc) {
            std::string f = argv[++i];
            if (f == "off") opts.fec_mode = novadesk::FecMode::OFF;
            else if (f == "strong") opts.fec_mode = novadesk::FecMode::STRONG;
            else opts.fec_mode = novadesk::FecMode::AUTO;
        } else if (arg == "--abr" && i + 1 < argc) {
            opts.abr_enabled = (std::atoi(argv[++i]) != 0);
        } else if (arg == "--mute-host") {
            opts.mute_host_audio = true;
        } else if (arg == "--permissions" && i + 1 < argc) {
            std::string p = argv[++i];
            if (p == "guest") opts.default_permissions = novadesk::kPermGuestGamepadOnly;
            else if (p == "all") opts.default_permissions = novadesk::kPermAll;
            else opts.default_permissions = static_cast<uint32_t>(std::strtoul(p.c_str(), nullptr, 0));
        } else if (arg == "--relay" && i + 1 < argc) {
            novadesk::parse_host_port(argv[++i], novadesk::kRelayTcpPort, opts.relay_server, opts.relay_port);
        } else if (arg == "--relay-token" && i + 1 < argc) {
            opts.relay_token = argv[++i];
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
        } else if (arg == "--probe") {
            return run_host_probe();
        } else if (arg == "-h" || arg == "--help") {
            std::cout << "RaguDesk v2.0 Linux Host (X11 + Wayland Native + Vulkan Video)\n"
                      << "Usage: ragudesk-host [--probe] [--backend auto|x11|wayland] [--encoder auto|vulkan|nvenc|vaapi|sw]\n"
                      << "       [--pin <6digits|random>] [--port 47989] [--fps 60] [--bitrate 15]\n"
                      << "       [--codec h264|hevc|av1|x264] [--chroma 420|444] [--hdr] [--rc cbr|vbr|cqp]\n"
                      << "       [--intra-refresh] [--fec off|auto|strong] [--abr 0|1] [--display 0]\n"
                      << "       [--mute-host] [--permissions all|guest|<mask>]\n"
                      << "       [--relay <host[:port]>] [--relay-token <secret>]\n"
                      << "       [--res <WxH>] [--virtual-solo|--virtual-extend|--no-virtual-display] [--no-audio]\n";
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
    engine.set_audio_encoder(std::make_unique<novadesk::OpusAudioEncoder>());
    engine.set_mic_sink(std::make_unique<novadesk::PulseVirtualMicSink>());
    engine.set_mic_decoder(std::make_unique<novadesk::OpusAudioDecoder>());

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
