#pragma once

#include "../../core/host_engine.hpp"
#include "../../core/protocol.hpp"
#include "../../core/relay.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace novadesk {

struct WinClientConnectOptions {
    std::string host = "127.0.0.1";
    uint16_t port = kControlPort;
    std::string pin;
    std::string trusted_token;
    std::string host_id;
    std::string host_name;
    bool encrypt = true;
    bool request_pair = true;
    bool fullscreen = false;
    bool immersive_mode = false;
    bool headless = false;
    int benchmark_frames = 0;
    std::string send_file_path;
    StreamConfig stream{};
    std::string relay_server;
    uint16_t relay_port = kRelayTcpPort;
    std::string relay_token;
    std::string remote_id;
    bool force_relay = false;

    // Optional GUI integration callbacks (invoked from session worker threads)
    std::function<void(const std::string&)> on_status;
    std::function<void(const FileTransferEvent&)> on_file_transfer;
    std::function<void(const std::string& error_msg)> on_closed;
};

class WinD3D11ClientSession {
public:
    explicit WinD3D11ClientSession(WinClientConnectOptions opts);
    ~WinD3D11ClientSession();

    WinD3D11ClientSession(const WinD3D11ClientSession&) = delete;
    WinD3D11ClientSession& operator=(const WinD3D11ClientSession&) = delete;

    // Launch session on an owned background thread (creates its own Win32 HWND + D3D11 swapchain).
    bool start_async();

    // Run session synchronously on the current thread (used by CLI client).
    int run_blocking();

    // Request graceful shutdown and join worker thread if started asynchronously.
    void stop();

    bool is_running() const { return running_.load(); }
    bool send_file(const std::string& local_path);
    void focus_window();

    std::string remote_host_id() const;
    std::string remote_host_name() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> running_{false};
    std::thread worker_;
};

int run_win_d3d11_client(const WinClientConnectOptions& opts);

} // namespace novadesk
