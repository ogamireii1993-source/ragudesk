#pragma once

#include "../../core/protocol.hpp"
#include <string>

namespace novadesk {

struct ClientConnectOptions {
    std::string host = "127.0.0.1";
    uint16_t port = kControlPort;
    std::string pin;
    StreamConfig stream{};
    bool encrypt = true;
    bool fullscreen = false;
    bool headless = false;
    int benchmark_frames = 0; // 0 = run interactively until closed
    std::string send_file_path;
    std::string trusted_token;
    bool request_pair = true;
};

int run_sdl3_client(const ClientConnectOptions& opts);

} // namespace novadesk
