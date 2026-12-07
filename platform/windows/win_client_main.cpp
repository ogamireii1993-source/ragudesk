#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "../../core/relay.hpp"
#include "../../core/trust_store.hpp"
#include "../common/opus_codec.hpp"
#include "win_d3d11_client.hpp"

#include <windows.h>

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void print_help() {
    std::cout << "RaguDesk 2.0 Windows Native Client (Direct3D 11 + Media Foundation + WAN Relay)\n"
              << "Usage: ragudesk-client [--host] <host_ip> [--pin <6digits>] [options]\n"
              << "  --host <ip>                Remote host IP or hostname\n"
              << "  --pin <6digits>            6-digit host PIN (optional if already paired)\n"
              << "  --port <port>              Control TCP port (default 47989)\n"
              << "  --fps <30..144>            Target FPS (default 60)\n"
              << "  --bitrate <Mbps>           Target bitrate Mbps (default 15)\n"
              << "  --codec <h264|hevc|av1>    Video codec (default h264)\n"
              << "  --chroma <420|444>         Chroma subsampling\n"
              << "  --hdr                      Request 10-bit HDR P010\n"
              << "  --fec <off|auto|strong>    Reed-Solomon FEC mode (default auto)\n"
              << "  --preset <desktop444|gaming|hdr|wan> Apply quality/latency preset\n"
              << "  --mute-host                Mute physical speakers on remote host\n"
              << "  --immersive                Start in Immersive Mode (Alt+Tab/Win -> Remote)\n"
              << "  --relay <host[:port]>      Connect via Zero-Knowledge WAN relay\n"
              << "  --relay-token <secret>     Relay server authentication token\n"
              << "  --remote-id <RD-XXXX-XXXX> Target Remote ID on relay\n"
              << "  --force-relay              Force blind E2EE relay transport (skip P2P punch)\n"
              << "  --display <idx>            Remote monitor index (default 0)\n"
              << "  --res <WxH>                Request remote resolution match (e.g. 1920x1080)\n"
              << "  --no-audio                 Disable audio\n"
              << "  --no-encrypt               Disable encryption\n"
              << "  --fullscreen               Start fullscreen\n"
              << "  --headless                 Run without opening window\n"
              << "  --benchmark <N>            Decode N frames and print stats\n"
              << "  --file <path>              Send file upon connecting\n"
              << "  --send-file <path>         Alias for --file\n"
              << "  -h, --help                 Show this help\n";
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);

    novadesk::WinClientConnectOptions opts;
    opts.stream.target_fps = 60;
    opts.stream.bitrate_kbps = 15000;
    opts.stream.video_codec = novadesk::VideoCodec::H264;
    opts.stream.audio_codec = novadesk::OpusAudioEncoder::is_compiled()
                                  ? novadesk::AudioCodec::OPUS
                                  : novadesk::AudioCodec::IMA_ADPCM;
    opts.stream.fec_mode = novadesk::FecMode::AUTO;
    opts.stream.abr_enabled = 1;
    opts.stream.low_latency_mode = 1;
    opts.stream.audio_enabled = 1;
    opts.stream.virtual_display_mode = 0;

    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--preset") {
            std::string p = argv[i + 1];
            if (p == "desktop444") novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::DESKTOP_444);
            else if (p == "gaming") novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::GAMING_ULL);
            else if (p == "hdr") novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::CINEMA_4K_HDR);
            else if (p == "wan") novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::WAN_SAVER);
        }
    }

    bool got_host = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) {
            opts.host = argv[++i];
            got_host = true;
        } else if (arg == "--pin" && i + 1 < argc) {
            opts.pin = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            opts.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--fps" && i + 1 < argc) {
            opts.stream.target_fps = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--bitrate" && i + 1 < argc) {
            opts.stream.bitrate_kbps = static_cast<uint32_t>(std::atoi(argv[++i]) * 1000);
        } else if (arg == "--display" && i + 1 < argc) {
            opts.stream.display_index = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--res" && i + 1 < argc) {
            std::string rs = argv[++i];
            size_t x = rs.find('x');
            if (x != std::string::npos) {
                opts.stream.desired_width = static_cast<uint16_t>(std::atoi(rs.substr(0, x).c_str()));
                opts.stream.desired_height = static_cast<uint16_t>(std::atoi(rs.substr(x + 1).c_str()));
                novadesk::sanitize_stream_resolution(opts.stream.desired_width, opts.stream.desired_height);
            }
        } else if (arg == "--codec" && i + 1 < argc) {
            std::string c = argv[++i];
            if (c == "hevc") opts.stream.video_codec = novadesk::VideoCodec::HEVC;
            else if (c == "av1") opts.stream.video_codec = novadesk::VideoCodec::AV1;
            else opts.stream.video_codec = novadesk::VideoCodec::H264;
        } else if (arg == "--chroma" && i + 1 < argc) {
            std::string ch = argv[++i];
            opts.stream.chroma = (ch == "444") ? novadesk::ChromaFormat::YUV444 : novadesk::ChromaFormat::YUV420;
        } else if (arg == "--hdr") {
            opts.stream.color_depth = novadesk::ColorDepth::BIT10_HDR;
        } else if (arg == "--fec" && i + 1 < argc) {
            std::string f = argv[++i];
            if (f == "off") opts.stream.fec_mode = novadesk::FecMode::OFF;
            else if (f == "strong") opts.stream.fec_mode = novadesk::FecMode::STRONG;
            else opts.stream.fec_mode = novadesk::FecMode::AUTO;
        } else if (arg == "--preset" && i + 1 < argc) {
            ++i;
        } else if (arg == "--mute-host") {
            opts.stream.mute_host_audio = 1;
        } else if (arg == "--immersive") {
            opts.immersive_mode = true;
        } else if (arg == "--relay" && i + 1 < argc) {
            novadesk::parse_host_port(argv[++i], novadesk::kRelayTcpPort, opts.relay_server, opts.relay_port);
        } else if (arg == "--relay-token" && i + 1 < argc) {
            opts.relay_token = argv[++i];
        } else if (arg == "--remote-id" && i + 1 < argc) {
            opts.remote_id = argv[++i];
        } else if (arg == "--force-relay") {
            opts.force_relay = true;
        } else if (arg == "--no-audio") {
            opts.stream.audio_enabled = 0;
        } else if (arg == "--no-encrypt") {
            opts.encrypt = false;
        } else if (arg == "--fullscreen") {
            opts.fullscreen = true;
        } else if (arg == "--headless") {
            opts.headless = true;
        } else if (arg == "--benchmark" && i + 1 < argc) {
            opts.benchmark_frames = std::atoi(argv[++i]);
        } else if ((arg == "--file" || arg == "--send-file") && i + 1 < argc) {
            opts.send_file_path = argv[++i];
        } else if (arg == "-h" || arg == "--help") {
            print_help();
            return 0;
        } else if (!arg.empty() && arg[0] != '-' && !got_host) {
            opts.host = arg;
            got_host = true;
        }
    }

    const bool via_relay = (!opts.relay_server.empty() && !opts.remote_id.empty());
    if ((got_host || via_relay) && opts.pin.empty()) {
        novadesk::SavedDevice dev;
        if (got_host && novadesk::find_saved_device(opts.host, dev)) {
            opts.trusted_token = dev.token;
        } else if (via_relay && novadesk::find_saved_device(opts.remote_id, dev)) {
            opts.trusted_token = dev.token;
        }
    }

    if ((!got_host && !via_relay) || (opts.pin.empty() && opts.trusted_token.empty())) {
        std::cerr << "Usage: ragudesk-client <host_ip | --relay h --remote-id RD-...> [--pin <6digits>] (PIN required on first pairing)\n";
        return 1;
    }

    return novadesk::run_win_d3d11_client(opts);
}
