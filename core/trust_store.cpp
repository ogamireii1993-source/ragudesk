#include "trust_store.hpp"
#include "crypto.hpp"
#include "session.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#ifndef _WIN32
#include <sys/stat.h>
#endif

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

void restrict_perms(const std::filesystem::path& path, unsigned int mode) {
#ifdef _WIN32
    (void)path;
    (void)mode;
#else
    ::chmod(path.c_str(), static_cast<mode_t>(mode));
#endif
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
                restrict_perms(dst, 0600);
            }
        }
    }
}

std::string get_config_dir_locked() {
    if (!g_dir_override.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(g_dir_override, ec);
        restrict_perms(g_dir_override, 0700);
        return g_dir_override;
    }
#ifdef _WIN32
    std::error_code tmp_ec;
    const char* appdata = std::getenv("APPDATA");
    const char* userprofile = std::getenv("USERPROFILE");
    std::filesystem::path base;
    if (appdata && *appdata) {
        base = std::filesystem::path(appdata);
    } else if (userprofile && *userprofile) {
        base = std::filesystem::path(userprofile) / "AppData" / "Roaming";
    } else {
        base = std::filesystem::temp_directory_path(tmp_ec);
    }
    std::filesystem::path dir = base / "RaguDesk";
    std::filesystem::path legacy = base / "NovaDesk";
#else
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
#endif
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    restrict_perms(dir, 0700);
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
    restrict_perms(path, 0600);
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
            if (cols.size() >= 8) d.mac_address = cols[7];
            if (cols.size() >= 9) d.encoder = cols[8];
            if (cols.size() >= 10) d.width = static_cast<uint16_t>(std::strtoul(cols[9].c_str(), nullptr, 10));
            if (cols.size() >= 11) d.height = static_cast<uint16_t>(std::strtoul(cols[10].c_str(), nullptr, 10));
            if (cols.size() >= 12 && !cols[11].empty()) d.route_mode = cols[11];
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
            << sanitize_field(d.token) << '\t'
            << sanitize_field(d.mac_address) << '\t'
            << sanitize_field(d.encoder) << '\t'
            << d.width << '\t'
            << d.height << '\t'
            << sanitize_field(d.route_mode.empty() ? "lan" : d.route_mode) << '\n';
    }
    write_secret_file(path, oss.str());
}

std::string sanitize_thumb_key(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(c));
        else out.push_back('_');
    }
    if (out.empty()) out = "unknown";
    return out;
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

std::string format_remote_id(const std::string& raw_id) {
    std::string hex;
    hex.reserve(8);
    for (unsigned char c : raw_id) {
        if (std::isxdigit(c)) {
            hex.push_back(static_cast<char>(std::toupper(c)));
            if (hex.size() == 8) break;
        }
    }
    if (hex.size() < 8) {
        Bytes32 digest = sha256(raw_id);
        static constexpr char kHex[] = "0123456789ABCDEF";
        hex.clear();
        for (int i = 0; i < 4; ++i) {
            hex.push_back(kHex[(digest[i] >> 4) & 0xF]);
            hex.push_back(kHex[digest[i] & 0xF]);
        }
    }
    return "RD-" + hex.substr(0, 4) + "-" + hex.substr(4, 4);
}

std::string local_remote_id() {
    return format_remote_id(load_or_create_host_id());
}

std::string device_thumbnail_path(const std::string& host_id_or_ip) {
    if (host_id_or_ip.empty()) return {};
    std::string dir;
    {
        std::lock_guard<std::mutex> lk(g_store_mu);
        dir = get_config_dir_locked() + "/thumbs";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    restrict_perms(dir, 0700);
    return dir + "/" + sanitize_thumb_key(host_id_or_ip) + ".bmp";
}

bool has_device_thumbnail(const std::string& host_id_or_ip) {
    std::string p = device_thumbnail_path(host_id_or_ip);
    if (p.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec) && std::filesystem::file_size(p, ec) >= 54;
}

bool save_device_thumbnail_bmp(const std::string& host_id_or_ip,
                               const uint8_t* bgra,
                               uint32_t src_w,
                               uint32_t src_h,
                               uint32_t src_stride,
                               uint32_t dst_w,
                               uint32_t dst_h) {
    if (!bgra || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0 ||
        src_stride < src_w * 4) {
        return false;
    }
    std::string out_path = device_thumbnail_path(host_id_or_ip);
    if (out_path.empty()) return false;

    uint32_t row_bytes = dst_w * 3;
    uint32_t row_pad = (4 - (row_bytes % 4)) % 4;
    uint32_t bmp_stride = row_bytes + row_pad;
    uint32_t pixel_bytes = bmp_stride * dst_h;
    uint32_t file_size = 54u + pixel_bytes;

    std::vector<uint8_t> file_buf(file_size, 0);
    // BITMAPFILEHEADER (14 bytes)
    file_buf[0] = 'B';
    file_buf[1] = 'M';
    auto write_le32 = [&](size_t off, uint32_t v) {
        file_buf[off + 0] = static_cast<uint8_t>(v & 0xFFu);
        file_buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        file_buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        file_buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto write_le16 = [&](size_t off, uint16_t v) {
        file_buf[off + 0] = static_cast<uint8_t>(v & 0xFFu);
        file_buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    };
    write_le32(2, file_size);
    write_le32(10, 54u);
    // BITMAPINFOHEADER (40 bytes)
    write_le32(14, 40u);
    write_le32(18, dst_w);
    write_le32(22, dst_h);
    write_le16(26, 1u);
    write_le16(28, 24u);
    write_le32(34, pixel_bytes);

    for (uint32_t y = 0; y < dst_h; ++y) {
        uint32_t sy = (y * src_h) / dst_h;
        if (sy >= src_h) sy = src_h - 1;
        const uint8_t* src_row = bgra + static_cast<size_t>(sy) * src_stride;
        // BMP is bottom-up
        uint8_t* dst_row = file_buf.data() + 54u + static_cast<size_t>(dst_h - 1 - y) * bmp_stride;
        for (uint32_t x = 0; x < dst_w; ++x) {
            uint32_t sx = (x * src_w) / dst_w;
            if (sx >= src_w) sx = src_w - 1;
            const uint8_t* sp = src_row + static_cast<size_t>(sx) * 4;
            dst_row[x * 3 + 0] = sp[0];
            dst_row[x * 3 + 1] = sp[1];
            dst_row[x * 3 + 2] = sp[2];
        }
    }

    std::string tmp_path = out_path + ".tmp";
    std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(file_buf.data()), static_cast<std::streamsize>(file_buf.size()));
    bool ok = ofs.good();
    ofs.close();
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        return false;
    }
    restrict_perms(tmp_path, 0600);
    std::error_code ec;
    std::filesystem::rename(tmp_path, out_path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp_path, rm_ec);
        return false;
    }
    return true;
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

bool remove_trusted_client(const std::string& client_id) {
    if (client_id.empty()) return false;
    std::lock_guard<std::mutex> lk(g_store_mu);
    std::string dir = get_config_dir_locked();
    auto list = read_trusted_locked(dir);
    auto old_sz = list.size();
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const TrustedClient& tc) { return tc.client_id == client_id; }),
               list.end());
    if (list.size() == old_sz) return false;
    write_trusted_locked(dir, list);
    return true;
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
            if (copy.mac_address.empty()) copy.mac_address = d.mac_address;
            if (copy.encoder.empty()) copy.encoder = d.encoder;
            if (copy.width == 0) copy.width = d.width;
            if (copy.height == 0) copy.height = d.height;
            if (copy.route_mode.empty()) copy.route_mode = d.route_mode;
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
