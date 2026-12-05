#include "sdl3_client.hpp"
#include "../../core/trust_store.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    novadesk::ClientConnectOptions opts;
    opts.stream.target_fps = 60;
    opts.stream.bitrate_kbps = 15000;
    opts.stream.video_codec = novadesk::VideoCodec::H264;
    opts.stream.audio_codec = novadesk::AudioCodec::IMA_ADPCM;
    opts.stream.audio_enabled = 1;

    bool got_host = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--pin" && i + 1 < argc) {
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
            }
        } else if (arg == "--codec" && i + 1 < argc) {
            std::string c = argv[++i];
            if (c == "hevc") opts.stream.video_codec = novadesk::VideoCodec::HEVC;
            else opts.stream.video_codec = novadesk::VideoCodec::H264;
        } else if (arg == "--virtual-mode" && i + 1 < argc) {
            std::string vm = argv[++i];
            if (vm == "extend") opts.stream.virtual_display_mode = 1;
            else if (vm == "off" || vm == "physical") opts.stream.virtual_display_mode = 0;
            else opts.stream.virtual_display_mode = 2;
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
        } else if (arg == "--send-file" && i + 1 < argc) {
            opts.send_file_path = argv[++i];
        } else if (arg == "-h" || arg == "--help") {
            std::cout << "RaguDesk Linux Native Client (SDL3 + FFmpeg)\n"
                      << "Usage: ragudesk-client <host_ip> [--pin <6digits>] [options]\n"
                      << "  --port <port>       Control TCP port (default 47989)\n"
                      << "  --fps <30..144>     Target FPS (default 60)\n"
                      << "  --bitrate <Mbps>    Target bitrate Mbps (default 15)\n"
                      << "  --codec <h264|hevc> Video codec (default h264)\n"
                      << "  --res <WxH>         Request remote resolution match (e.g. 1440x900)\n"
                      << "  --virtual-mode <m>  Virtual display mode: solo|extend|off (default solo)\n"
                      << "  --display <idx>     Remote monitor index (default 0)\n"
                      << "  --no-audio          Disable audio\n"
                      << "  --fullscreen        Start fullscreen\n"
                      << "  --headless          Run without opening window\n"
                      << "  --benchmark <N>     Decode N frames and print stats\n"
                      << "  --send-file <path>  Send file upon connecting\n";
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
        std::cerr << "Usage: ragudesk-client <host_ip> [--pin <6digits>] (PIN required on first pairing)\n";
        return 1;
    }

    return novadesk::run_sdl3_client(opts);
}
