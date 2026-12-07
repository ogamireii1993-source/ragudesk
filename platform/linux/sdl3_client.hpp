#pragma once

#include "../../core/protocol.hpp"
#include "../../core/relay.hpp"
#include <string>

namespace novadesk {

struct ClientConnectOptions {
    std::string host = "127.0.0.1";
    uint16_t port = kControlPort;
    std::string pin;
    StreamConfig stream{};
    DecoderBackendPref decoder_pref = DecoderBackendPref::AUTO;
    bool encrypt = true;
    bool fullscreen = false;
    bool headless = false;
    bool push_to_talk = false;
    float mouse_sensitivity = 1.0f;
    bool smooth_pacing = false;
    int benchmark_frames = 0; // 0 = run interactively until closed
    std::string send_file_path;
    std::string trusted_token;
    bool request_pair = true;
    std::string relay_server;
    uint16_t relay_port = kRelayTcpPort;
    std::string relay_token;
    std::string remote_id;
    bool force_relay = false;
};

int run_sdl3_client(const ClientConnectOptions& opts);

} // namespace novadesk
