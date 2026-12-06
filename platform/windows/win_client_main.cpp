#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "../../core/trust_store.hpp"
#include "win_d3d11_client.hpp"

#include <windows.h>

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void print_help() {
    std::cout << "RaguDesk 1.3 Windows Native Client (Direct3D 11 + Media Foundation)\n"
              << "Usage: ragudesk-client [--host] <host_ip> [--pin <6digits>] [options]\n"
              << "  --host <ip>         Remote host IP or hostname\n"
              << "  --pin <6digits>     6-digit host PIN (optional if already paired)\n"
              << "  --port <port>       Control TCP port (default 47989)\n"
              << "  --fps <30..144>     Target FPS (default 60)\n"
              << "  --bitrate <Mbps>    Target bitrate Mbps (default 15)\n"
              << "  --codec <h264|hevc> Video codec (default h264)\n"
              << "  --display <idx>     Remote monitor index (default 0)\n"
              << "  --res <WxH>         Request remote resolution match (e.g. 1920x1080)\n"
              << "  --no-audio          Disable audio\n"
              << "  --no-encrypt        Disable encryption\n"
              << "  --fullscreen        Start fullscreen\n"
              << "  --headless          Run without opening window\n"
              << "  --benchmark <N>     Decode N frames and print stats\n"
              << "  --file <path>       Send file upon connecting\n"
              << "  --send-file <path>  Alias for --file\n"
              << "  -h, --help          Show this help\n";
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);

    novadesk::WinClientConnectOptions opts;
    opts.stream.target_fps = 60;
    opts.stream.bitrate_kbps = 15000;
    opts.stream.video_codec = novadesk::VideoCodec::H264;
    opts.stream.audio_codec = novadesk::AudioCodec::IMA_ADPCM;
    opts.stream.audio_enabled = 1;
    opts.stream.virtual_display_mode = 0;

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
            else opts.stream.video_codec = novadesk::VideoCodec::H264;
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

    if (got_host && opts.pin.empty()) {
        novadesk::SavedDevice dev;
        if (novadesk::find_saved_device(opts.host, dev)) {
            opts.trusted_token = dev.token;
        }
    }

    if (!got_host || (opts.pin.empty() && opts.trusted_token.empty())) {
        std::cerr << "Usage: ragudesk-client [--host] <host_ip> [--pin <6digits>] (PIN required on first pairing)\n";
        return 1;
    }

    return novadesk::run_win_d3d11_client(opts);
}
