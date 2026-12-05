#include "trust_store.hpp"
#include "crypto.hpp"
#include "session.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <sys/stat.h>

namespace novadesk {

namespace {

std::mutex g_store_mu;
std::string g_dir_override;

std::string sanitize_field(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\t' || c == '\n' || c == '\r') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

std::string random_hex(size_t num_bytes) {
    std::vector<uint8_t> raw(num_bytes);
    csprng_bytes(raw.data(), raw.size());
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(num_bytes * 2);
    for (uint8_t b : raw) {
        out.push_back(kHex[(b >> 4) & 0xF]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

void migrate_legacy_dir_if_needed(const std::filesystem::path& legacy_dir,
                                  const std::filesystem::path& new_dir) {
    std::error_code ec;
    if (std::filesystem::exists(new_dir / "host_id", ec) ||
        std::filesystem::exists(new_dir / "client_id", ec)) {
        return;
    }
    if (!std::filesystem::is_directory(legacy_dir, ec)) return;

    static constexpr const char* kFiles[] = {
        "host_id", "host_pin", "client_id", "trusted_clients.conf", "saved_devices.conf"
    };
    for (const char* fname : kFiles) {
        std::filesystem::path src = legacy_dir / fname;
        std::filesystem::path dst = new_dir / fname;
        if (std::filesystem::is_regular_file(src, ec) && !std::filesystem::exists(dst, ec)) {
            if (std::filesystem::copy_file(src, dst, std::filesystem::copy_options::skip_existing, ec)) {
                ::chmod(dst.c_str(), 0600);
            }
        }
    }
}

std::string get_config_dir_locked() {
    if (!g_dir_override.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(g_dir_override, ec);
        ::chmod(g_dir_override.c_str(), 0700);
        return g_dir_override;
    }
    const char* home = std::getenv("HOME");
    std::filesystem::path base = home ? std::filesystem::path(home) : std::filesystem::path("/tmp");
#ifdef __APPLE__
    std::filesystem::path dir = base / "Library" / "Application Support" / "RaguDesk";
    std::filesystem::path legacy = base / "Library" / "Application Support" / "NovaDesk";
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::filesystem::path dir = (xdg && *xdg)
        ? (std::filesystem::path(xdg) / "ragudesk")
        : (base / ".config" / "ragudesk");
    std::filesystem::path legacy = (xdg && *xdg)
        ? (std::filesystem::path(xdg) / "novadesk")
        : (base / ".config" / "novadesk");
#endif
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ::chmod(dir.c_str(), 0700);
    migrate_legacy_dir_if_needed(legacy, dir);
    return dir.string();
}

std::string read_trimmed_file(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return {};
    std::string line;
    std::getline(ifs, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

void write_secret_file(const std::string& path, const std::string& content) {
    std::ofstream ofs(path, std::ios::trunc);
    if (!ofs.is_open()) return;
    ofs << content;
    ofs.close();
    ::chmod(path.c_str(), 0600);
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> cols;
    std::stringstream ss(line);
    std::string item;
    while (std::getline(ss, item, '\t')) {
        cols.push_back(item);
    }
    return cols;
}

std::vector<TrustedClient> read_trusted_locked(const std::string& dir) {
    std::vector<TrustedClient> out;
    std::ifstream ifs(dir + "/trusted_clients.conf");
    if (!ifs.is_open()) return out;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty()) continue;
        auto cols = split_tabs(line);
        if (cols.size() >= 3 && !cols[0].empty() && !cols[2].empty()) {
            out.push_back(TrustedClient{cols[0], cols[1], cols[2]});
        }
    }
    return out;
}

void write_trusted_locked(const std::string& dir, const std::vector<TrustedClient>& list) {
    std::string path = dir + "/trusted_clients.conf";
    std::ostringstream oss;
    for (const auto& tc : list) {
        oss << sanitize_field(tc.client_id) << '\t'
            << sanitize_field(tc.client_name) << '\t'
            << sanitize_field(tc.token) << '\n';
    }
    write_secret_file(path, oss.str());
}

std::vector<SavedDevice> read_saved_locked(const std::string& dir) {
    std::vector<SavedDevice> out;
    std::ifstream ifs(dir + "/saved_devices.conf");
    if (!ifs.is_open()) return out;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty()) continue;
        auto cols = split_tabs(line);
        if (cols.size() >= 7 && !cols[0].empty() && !cols[6].empty()) {
            SavedDevice d;
            d.host_id = cols[0];
            d.hostname = cols[1];
            d.os_name = cols[2];
            d.ip = cols[3];
            d.port = static_cast<uint16_t>(std::strtoul(cols[4].c_str(), nullptr, 10));
            if (d.port == 0) d.port = kControlPort;
            d.last_connected = static_cast<uint64_t>(std::strtoull(cols[5].c_str(), nullptr, 10));
            d.token = cols[6];
            out.push_back(std::move(d));
        }
    }
    return out;
}

void write_saved_locked(const std::string& dir, const std::vector<SavedDevice>& list) {
    std::string path = dir + "/saved_devices.conf";
    std::ostringstream oss;
    for (const auto& d : list) {
        oss << sanitize_field(d.host_id) << '\t'
            << sanitize_field(d.hostname) << '\t'
            << sanitize_field(d.os_name) << '\t'
            << sanitize_field(d.ip) << '\t'
            << d.port << '\t'
            << d.last_connected << '\t'
            << sanitize_field(d.token) << '\n';
    }
    write_secret_file(path, oss.str());
}

} // namespace

void set_config_dir_override(const std::string& dir) {
    std::lock_guard<std::mutex> lk(g_store_mu);
    g_dir_override = dir;
}

std::string novadesk_config_dir() {
    std::lock_guard<std::mutex> lk(g_store_mu);
    return get_config_dir_locked();
}

std::string load_or_create_host_id() {
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string path = get_config_dir_locked() + "/host_id";
    std::string id = read_trimmed_file(path);
    if (id.size() >= 16) return id;
    id = random_hex(16);
    write_secret_file(path, id + "\n");
    return id;
}

std::string load_or_create_host_pin() {
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string path = get_config_dir_locked() + "/host_pin";
    std::string pin = read_trimmed_file(path);
    if (pin.size() >= 4) return pin;
    pin = generate_random_pin();
    write_secret_file(path, pin + "\n");
    return pin;
}

void save_host_pin(const std::string& pin) {
    if (pin.empty()) return;
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string path = get_config_dir_locked() + "/host_pin";
    write_secret_file(path, sanitize_field(pin) + "\n");
}

std::string load_or_create_client_id() {
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string path = get_config_dir_locked() + "/client_id";
    std::string id = read_trimmed_file(path);
    if (id.size() >= 16) return id;
    id = random_hex(16);
    write_secret_file(path, id + "\n");
    return id;
}

void add_trusted_client(const TrustedClient& tc) {
    if (tc.client_id.empty() || tc.token.empty()) return;
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string dir = get_config_dir_locked();
    auto list = read_trusted_locked(dir);
    bool updated = false;
    for (auto& e : list) {
        if (e.client_id == tc.client_id) {
            e.client_name = tc.client_name;
            e.token = tc.token;
            updated = true;
            break;
        }
    }
    if (!updated) list.push_back(tc);
    write_trusted_locked(dir, list);
}

std::string find_trusted_token(const std::string& client_id) {
    if (client_id.empty()) return {};
    std::lock_guard<std::mutex> lk(g_store_mu);
    auto list = read_trusted_locked(get_config_dir_locked());
    for (const auto& e : list) {
        if (e.client_id == client_id) return e.token;
    }
    return {};
}

std::vector<TrustedClient> list_trusted_clients() {
    std::lock_guard<std::mutex> lk(g_store_mu);
    return read_trusted_locked(get_config_dir_locked());
}

void clear_trusted_clients() {
    std::lock_guard<std::mutex> lk(g_store_mu);
    write_trusted_locked(get_config_dir_locked(), {});
}

void upsert_saved_device(const SavedDevice& dev) {
    if (dev.host_id.empty() || dev.token.empty()) return;
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string dir = get_config_dir_locked();
    auto list = read_saved_locked(dir);

    SavedDevice copy = dev;
    if (copy.last_connected == 0) {
        copy.last_connected = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
    }

    bool updated = false;
    for (auto& d : list) {
        if (d.host_id == copy.host_id) {
            d = copy;
            updated = true;
            break;
        }
    }
    if (!updated) list.push_back(std::move(copy));
    std::sort(list.begin(), list.end(), [](const SavedDevice& a, const SavedDevice& b) {
        return a.last_connected > b.last_connected;
    });
    write_saved_locked(dir, list);
}

std::vector<SavedDevice> list_saved_devices() {
    std::lock_guard<std::mutex> lk(g_store_mu);
    auto list = read_saved_locked(get_config_dir_locked());
    std::sort(list.begin(), list.end(), [](const SavedDevice& a, const SavedDevice& b) {
        return a.last_connected > b.last_connected;
    });
    return list;
}

bool find_saved_device(const std::string& host_id_or_ip, SavedDevice& out_dev) {
    if (host_id_or_ip.empty()) return false;
    std::lock_guard<std::mutex> lk(g_store_mu);
    auto list = read_saved_locked(get_config_dir_locked());
    for (const auto& d : list) {
        if (d.host_id == host_id_or_ip) {
            out_dev = d;
            return true;
        }
    }
    for (const auto& d : list) {
        if (d.ip == host_id_or_ip) {
            out_dev = d;
            return true;
        }
    }
    return false;
}

void remove_saved_device(const std::string& host_id) {
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string dir = get_config_dir_locked();
    auto list = read_saved_locked(dir);
    list.erase(std::remove_if(list.begin(), list.end(), [&](const SavedDevice& d) {
        return d.host_id == host_id;
    }), list.end());
    write_saved_locked(dir, list);
}

} // namespace novadesk
