#pragma once

#include "protocol.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace novadesk {

struct TrustedClient {
    std::string client_id;
    std::string client_name;
    std::string token;
};

struct SavedDevice {
    std::string host_id;
    std::string hostname;
    std::string os_name;
    std::string ip;
    std::string token;
    uint16_t port = kControlPort;
    uint64_t last_connected = 0;
};

// Optional override (used in unit tests for isolated config dir)
void set_config_dir_override(const std::string& dir);
std::string novadesk_config_dir();

// Host identity & persistent PIN
std::string load_or_create_host_id();
std::string load_or_create_host_pin();
void save_host_pin(const std::string& pin);

// Client identity
std::string load_or_create_client_id();

// Host-side trusted paired clients
void add_trusted_client(const TrustedClient& tc);
std::string find_trusted_token(const std::string& client_id);
std::vector<TrustedClient> list_trusted_clients();
void clear_trusted_clients();

// Client-side saved paired remote hosts (1-click reconnect, no PIN)
void upsert_saved_device(const SavedDevice& dev);
std::vector<SavedDevice> list_saved_devices();
bool find_saved_device(const std::string& host_id_or_ip, SavedDevice& out_dev);
void remove_saved_device(const std::string& host_id);

} // namespace novadesk
