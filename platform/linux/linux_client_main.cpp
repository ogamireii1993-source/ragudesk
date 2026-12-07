#include "sdl3_client.hpp"
#include "../common/opus_codec.hpp"
#include "../../core/trust_store.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    novadesk::ClientConnectOptions opts;
    opts.stream.target_fps = 60;
    opts.stream.bitrate_kbps = 15000;
    opts.stream.video_codec = novadesk::VideoCodec::H264;
    opts.stream.audio_codec = novadesk::OpusAudioEncoder::is_compiled()
                                  ? novadesk::AudioCodec::OPUS
                                  : novadesk::AudioCodec::IMA_ADPCM;
    opts.stream.audio_enabled = 1;
    opts.stream.audio_bitrate_kbps = 128;

    // First pass: apply preset first so individual flags override cleanly regardless of order.
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--preset" && i + 1 < argc) {
            std::string pr = argv[i + 1];
            if (pr == "desktop" || pr == "desktop444") {
                novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::DESKTOP_444);
            } else if (pr == "gaming") {
                novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::GAMING_ULL);
            } else if (pr == "4k" || pr == "hdr") {
                novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::CINEMA_4K_HDR);
            } else if (pr == "wan") {
                novadesk::apply_stream_preset(opts.stream, novadesk::StreamPreset::WAN_SAVER);
            }
        }
    }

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
            else if (c == "av1") opts.stream.video_codec = novadesk::VideoCodec::AV1;
            else opts.stream.video_codec = novadesk::VideoCodec::H264;
        } else if (arg == "--decoder" && i + 1 < argc) {
            std::string d = argv[++i];
            if (d == "vulkan") opts.decoder_pref = novadesk::DecoderBackendPref::VULKAN;
            else if (d == "vaapi") opts.decoder_pref = novadesk::DecoderBackendPref::VAAPI;
            else if (d == "nvdec") opts.decoder_pref = novadesk::DecoderBackendPref::NVDEC;
            else if (d == "sw" || d == "cpu") opts.decoder_pref = novadesk::DecoderBackendPref::SOFTWARE;
            else opts.decoder_pref = novadesk::DecoderBackendPref::AUTO;
        } else if (arg == "--encoder" && i + 1 < argc) {
            std::string e = argv[++i];
            if (e == "vulkan") opts.stream.encoder_pref = novadesk::EncoderBackendPref::VULKAN;
            else if (e == "nvenc") opts.stream.encoder_pref = novadesk::EncoderBackendPref::NVENC;
            else if (e == "vaapi") opts.stream.encoder_pref = novadesk::EncoderBackendPref::VAAPI;
            else if (e == "sw" || e == "x264") opts.stream.encoder_pref = novadesk::EncoderBackendPref::SOFTWARE;
            else opts.stream.encoder_pref = novadesk::EncoderBackendPref::AUTO;
        } else if (arg == "--chroma" && i + 1 < argc) {
            std::string ch = argv[++i];
            opts.stream.chroma = (ch == "444") ? novadesk::ChromaFormat::YUV444 : novadesk::ChromaFormat::YUV420;
        } else if (arg == "--hdr") {
            opts.stream.color_depth = novadesk::ColorDepth::BIT10_HDR;
        } else if (arg == "--rc" && i + 1 < argc) {
            std::string rc = argv[++i];
            if (rc == "vbr") opts.stream.rc_mode = novadesk::RateControlMode::VBR;
            else if (rc == "cqp") opts.stream.rc_mode = novadesk::RateControlMode::CQP;
            else opts.stream.rc_mode = novadesk::RateControlMode::CBR;
        } else if (arg == "--intra-refresh") {
            opts.stream.intra_refresh = 1;
        } else if (arg == "--no-abr") {
            opts.stream.abr_enabled = 0;
        } else if (arg == "--audio-codec" && i + 1 < argc) {
            std::string ac = argv[++i];
            if (ac == "adpcm") opts.stream.audio_codec = novadesk::AudioCodec::IMA_ADPCM;
            else if (ac == "pcm") opts.stream.audio_codec = novadesk::AudioCodec::PCM16;
            else opts.stream.audio_codec = novadesk::AudioCodec::OPUS;
        } else if (arg == "--audio-bitrate" && i + 1 < argc) {
            opts.stream.audio_bitrate_kbps = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--mic") {
            opts.stream.mic_enabled = 1;
        } else if (arg == "--ptt") {
            opts.push_to_talk = true;
            opts.stream.mic_enabled = 1;
        } else if (arg == "--mouse-sens" && i + 1 < argc) {
            opts.mouse_sensitivity = std::clamp(std::strtof(argv[++i], nullptr), 0.25f, 3.0f);
        } else if (arg == "--pacing" && i + 1 < argc) {
            std::string pm = argv[++i];
            opts.smooth_pacing = (pm == "smooth");
        } else if (arg == "--mute-host") {
            opts.stream.mute_host_audio = 1;
        } else if (arg == "--fec" && i + 1 < argc) {
            std::string f = argv[++i];
            if (f == "off") opts.stream.fec_mode = novadesk::FecMode::OFF;
            else if (f == "strong") opts.stream.fec_mode = novadesk::FecMode::STRONG;
            else opts.stream.fec_mode = novadesk::FecMode::AUTO;
        } else if (arg == "--preset" && i + 1 < argc) {
            ++i; // already applied in first pass
        } else if (arg == "--relay" && i + 1 < argc) {
            novadesk::parse_host_port(argv[++i], novadesk::kRelayTcpPort, opts.relay_server, opts.relay_port);
        } else if (arg == "--relay-token" && i + 1 < argc) {
            opts.relay_token = argv[++i];
        } else if (arg == "--remote-id" && i + 1 < argc) {
            opts.remote_id = argv[++i];
        } else if (arg == "--force-relay") {
            opts.force_relay = true;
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
            std::cout << "RaguDesk v2.0 Linux Native Client (SDL3 Vulkan + FFmpeg HW)\n"
                      << "Usage: ragudesk-client <host_ip> [--pin <6digits>] [options]\n"
                      << "  --port <port>              Control TCP port (default 47989)\n"
                      << "  --fps <30..144>            Target FPS (default 60)\n"
                      << "  --bitrate <Mbps>           Target bitrate Mbps (default 15)\n"
                      << "  --codec <h264|hevc|av1>    Video codec (default h264)\n"
                      << "  --decoder <auto|vulkan|vaapi|nvdec|sw> Hardware decoder preference\n"
                      << "  --encoder <auto|vulkan|nvenc|vaapi|sw> Preferred host encoder\n"
                      << "  --chroma <420|444>         Chroma subsampling\n"
                      << "  --hdr                      Request 10-bit HDR P010\n"
                      << "  --rc <cbr|vbr|cqp>         Rate control mode\n"
                      << "  --intra-refresh            Request intra-refresh stream\n"
                      << "  --no-abr                   Disable adaptive bitrate\n"
                      << "  --fec <off|auto|strong>    Reed-Solomon FEC mode\n"
                      << "  --audio-codec <opus|adpcm|pcm> Audio codec (default opus if available)\n"
                      << "  --audio-bitrate <kbps>     Audio bitrate kbps (default 128)\n"
                      << "  --mic                      Enable bidirectional microphone passthrough\n"
                      << "  --ptt                      Start with Push-to-Talk (Right Alt, toggle Ctrl+Alt+P)\n"
                      << "  --mouse-sens <0.25..3.0>   Relative mouse sensitivity multiplier (default 1.0)\n"
                      << "  --pacing <min|smooth>      Frame pacing: min latency or adaptive smooth (default min)\n"
                      << "  --mute-host                Mute physical speakers on remote host\n"
                      << "  --preset <desktop444|gaming|hdr|wan> Apply quality/latency preset\n"
                      << "  --relay <host[:port]>      Connect via Zero-Knowledge WAN relay\n"
                      << "  --relay-token <secret>     Relay server authentication token\n"
                      << "  --remote-id <RD-XXXX-XXXX> Target Remote ID on relay\n"
                      << "  --force-relay              Force blind E2EE relay transport (skip P2P hole-punch)\n"
                      << "  --res <WxH>                Request remote resolution match (e.g. 1440x900)\n"
                      << "  --virtual-mode <m>         Virtual display mode: solo|extend|off (default solo)\n"
                      << "  --display <idx>            Remote monitor index (default 0)\n"
                      << "  --no-audio                 Disable audio\n"
                      << "  --fullscreen               Start fullscreen\n"
                      << "  --headless                 Run without opening window\n"
                      << "  --benchmark <N>            Decode N frames and print stats\n"
                      << "  --send-file <path>         Send file upon connecting\n";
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

    return novadesk::run_sdl3_client(opts);
}
