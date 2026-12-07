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
    std::string mac_address;
    std::string encoder;
    uint16_t width = 0;
    uint16_t height = 0;
    std::string route_mode = "lan"; // "lan" or "remote"
};

// Optional override (used in unit tests for isolated config dir)
void set_config_dir_override(const std::string& dir);
std::string novadesk_config_dir();

// Host identity & persistent PIN
std::string load_or_create_host_id();
std::string load_or_create_host_pin();
void save_host_pin(const std::string& pin);
std::string format_remote_id(const std::string& raw_id);
std::string local_remote_id();

// Cached desktop preview thumbnails (320x180 24-bit BMP, zero external dependencies)
std::string device_thumbnail_path(const std::string& host_id_or_ip);
bool has_device_thumbnail(const std::string& host_id_or_ip);
bool save_device_thumbnail_bmp(const std::string& host_id_or_ip,
                               const uint8_t* bgra,
                               uint32_t src_w,
                               uint32_t src_h,
                               uint32_t src_stride,
                               uint32_t dst_w = 320,
                               uint32_t dst_h = 180);

// Client identity
std::string load_or_create_client_id();

// Host-side trusted paired clients
void add_trusted_client(const TrustedClient& tc);
std::string find_trusted_token(const std::string& client_id);
std::vector<TrustedClient> list_trusted_clients();
bool remove_trusted_client(const std::string& client_id);
void clear_trusted_clients();

// Client-side saved paired remote hosts (1-click reconnect, no PIN)
void upsert_saved_device(const SavedDevice& dev);
std::vector<SavedDevice> list_saved_devices();
bool find_saved_device(const std::string& host_id_or_ip, SavedDevice& out_dev);
void remove_saved_device(const std::string& host_id);

} // namespace novadesk
