#include "../../core/discovery.hpp"
#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "ffmpeg_encoder.hpp"
#include "linux_backend.hpp"
#include "pulse_audio.hpp"

#include <gtk/gtk.h>
#include <glib-unix.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

static const char* kObsidianCoralCss = R"CSS(
window {
    background: linear-gradient(180deg, #0E131D 0%, #0A0E15 100%);
    color: #F1F5F9;
    font-family: "Inter", "Noto Sans", sans-serif;
    font-size: 13px;
}
.sidebar {
    background-color: #111722;
    border-right: 1px solid rgba(255, 255, 255, 0.08);
    padding: 18px 14px 14px 14px;
}
.drawer {
    background-color: #111722;
    border-left: 1px solid rgba(255, 255, 255, 0.08);
    padding: 18px 14px 14px 14px;
}
.brand-badge {
    background: linear-gradient(135deg, #E9534F 0%, #F47A60 100%);
    color: #FFFFFF;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 12px;
    font-weight: 800;
    border-radius: 8px;
    min-width: 30px;
    min-height: 30px;
}
.brand-name {
    font-size: 16px;
    font-weight: 700;
    color: #F8FAFC;
    letter-spacing: -0.2px;
}
.brand-ver {
    background-color: #1E2634;
    color: #94A3B8;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 6px;
    padding: 1px 6px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 600;
}
.brand-sub {
    color: #7D8B9D;
    font-size: 11px;
    font-weight: 500;
}
.footer-cap {
    color: #64748B;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 9.5px;
}
.page-title {
    font-size: 22px;
    font-weight: 700;
    color: #F8FAFC;
    letter-spacing: -0.3px;
}
.drawer-title {
    font-size: 15px;
    font-weight: 700;
    color: #F8FAFC;
}
.card-title {
    font-size: 14px;
    font-weight: 700;
    color: #F1F5F9;
}
.section-k {
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 0.9px;
    color: #7D8B9D;
}
.field-lbl {
    font-size: 12px;
    font-weight: 500;
    color: #94A3B8;
}
.subtitle {
    color: #7D8B9D;
    font-size: 11.5px;
}
.mono-info {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #8A96A8;
}
.card-surface {
    background-color: #161E2B;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 13px;
    padding: 13px 15px;
}
.pin-hero-card {
    background-color: #161C29;
    border: 1px solid rgba(244, 162, 132, 0.50);
    border-radius: 14px;
    padding: 14px 17px;
    box-shadow: 0 0 22px rgba(233, 83, 79, 0.14);
}
.pin-keycap {
    background-color: #202838;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    min-width: 36px;
    min-height: 42px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 21px;
    font-weight: 800;
    color: #FFFFFF;
}
.metric-v {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 16px;
    font-weight: 700;
    color: #F8FAFC;
}
.pill-live {
    background-color: #133429;
    border: 1px solid rgba(52, 211, 153, 0.42);
    color: #34D399;
    border-radius: 999px;
    padding: 3px 11px;
    font-size: 11px;
    font-weight: 600;
}
.pill-idle {
    background-color: #1E2634;
    border: 1px solid rgba(255, 255, 255, 0.10);
    color: #94A3B8;
    border-radius: 999px;
    padding: 3px 11px;
    font-size: 11px;
    font-weight: 600;
}
button.nav-btn {
    background-color: transparent;
    background-image: none;
    color: #94A3B8;
    font-size: 13px;
    font-weight: 600;
    border-radius: 10px;
    padding: 9px 12px;
    border: none;
    box-shadow: none;
}
button.nav-btn:hover {
    background-color: #1A2231;
    color: #F8FAFC;
}
button.nav-btn.nav-active {
    background-image: linear-gradient(90deg, #E9534F 0%, #F47A60 100%);
    color: #FFFFFF;
    box-shadow: 0 4px 14px rgba(233, 83, 79, 0.25);
}
button.primary-btn {
    background-image: linear-gradient(90deg, #E9534F 0%, #F47A60 100%);
    color: #FFFFFF;
    font-size: 12px;
    font-weight: 600;
    border-radius: 8px;
    padding: 6px 14px;
    border: none;
    box-shadow: none;
}
button.primary-btn:hover {
    opacity: 0.92;
}
button.action-btn {
    background-color: #202838;
    background-image: none;
    color: #E2E8F0;
    font-size: 12px;
    font-weight: 600;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 5px 12px;
    box-shadow: none;
}
button.action-btn:hover {
    background-color: #293347;
    border-color: rgba(255, 255, 255, 0.18);
}
button.action-btn:disabled {
    opacity: 0.45;
}
button.icon-btn {
    background-color: transparent;
    background-image: none;
    color: #8A96A8;
    border: none;
    border-radius: 7px;
    padding: 4px;
    min-width: 26px;
    min-height: 26px;
    box-shadow: none;
}
button.icon-btn:hover {
    background-color: #1E2634;
    color: #F8FAFC;
}
button.quit-btn {
    background-color: rgba(233, 83, 79, 0.12);
    background-image: none;
    color: #FCA5A5;
    font-size: 12px;
    font-weight: 600;
    border: 1px solid rgba(233, 83, 79, 0.36);
    border-radius: 10px;
    padding: 8px 10px;
    box-shadow: none;
}
button.quit-btn:hover {
    background-color: #E9534F;
    border-color: #E9534F;
    color: #FFFFFF;
}
.quit-confirm {
    background-color: rgba(233, 83, 79, 0.12);
    border: 1px solid rgba(233, 83, 79, 0.38);
    border-radius: 10px;
    padding: 8px 9px;
}
.quit-warn {
    color: #FCA5A5;
    font-size: 11px;
    font-weight: 600;
}
dropdown > button {
    background-color: #202838;
    background-image: none;
    color: #F1F5F9;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 10px;
    min-height: 28px;
    font-size: 12px;
    box-shadow: none;
}
dropdown > button:hover {
    background-color: #293347;
    border-color: rgba(255, 255, 255, 0.18);
}
popover > contents {
    background-color: #161E2B;
    color: #F1F5F9;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 10px;
}
popover listview row:selected {
    background-color: #232D3F;
    color: #F8FAFC;
}
entry {
    background-color: #0E131C;
    color: #F1F5F9;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 9px;
    min-height: 28px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 12px;
}
entry:focus-within {
    border-color: #F47A60;
}
switch {
    background-color: #202838;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 999px;
    min-width: 42px;
    min-height: 22px;
}
switch:checked {
    background-color: #E9534F;
    border-color: #E9534F;
}
switch.audio-switch:checked {
    background-color: #22C594;
    border-color: #22C594;
}
switch > slider {
    background-color: #FFFFFF;
    border-radius: 999px;
    min-width: 16px;
    min-height: 16px;
    margin: 2px;
}
scale trough {
    background-color: #202838;
    border: none;
    border-radius: 999px;
    min-height: 5px;
}
scale highlight {
    background-image: linear-gradient(90deg, #E9534F 0%, #F47A60 100%);
    border-radius: 999px;
}
scale slider {
    background-color: #FFFFFF;
    border: none;
    border-radius: 999px;
    min-width: 14px;
    min-height: 14px;
    margin: -5px 0;
}
.transfer-row {
    background-color: #161E2B;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 10px;
    padding: 9px 10px;
}
.t-name {
    font-size: 12px;
    font-weight: 600;
    color: #F1F5F9;
}
.t-speed {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 11px;
    color: #94A3B8;
}
.t-arrow-in {
    color: #F47A60;
    font-weight: 800;
    font-size: 13px;
}
.t-arrow-out {
    color: #34D399;
    font-weight: 800;
    font-size: 13px;
}
.t-ok {
    color: #34D399;
    font-size: 11px;
    font-weight: 600;
}
.t-fail {
    color: #F87171;
    font-size: 11px;
    font-weight: 600;
}
progressbar trough {
    background-color: #1F2937;
    border-radius: 999px;
    min-height: 5px;
}
progressbar progress {
    background-color: #22C594;
    border-radius: 999px;
    min-height: 5px;
}
button.drop-zone {
    background-color: #141B27;
    background-image: none;
    color: #8A96A8;
    border: 1px dashed rgba(255, 255, 255, 0.18);
    border-radius: 10px;
    padding: 14px 10px;
    font-size: 12px;
    font-weight: 500;
    box-shadow: none;
}
button.drop-zone:hover,
button.drop-zone.drop-hover {
    background-color: rgba(244, 122, 96, 0.10);
    border-color: #F47A60;
    color: #F8FAFC;
}
list {
    background-color: #161E2B;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 10px;
}
list > row {
    padding: 9px 12px;
    border-bottom: 1px solid rgba(255, 255, 255, 0.06);
    color: #F1F5F9;
}
list > row:hover {
    background-color: #1E2738;
}
list > row:selected {
    background-color: #253044;
    color: #FFFFFF;
}
separator {
    background-color: rgba(255, 255, 255, 0.08);
}
)CSS";

struct TransferRecord {
    uint32_t transfer_id = 0;
    std::string filename;
    std::string full_path;
    bool incoming = true;
    uint64_t bytes_done = 0;
    uint64_t total_bytes = 0;
    bool completed = false;
    bool failed = false;
    double speed_mbps = 0.0;
    std::chrono::steady_clock::time_point last_ts{};
    uint64_t last_bytes = 0;
};

struct AppState {
    std::unique_ptr<novadesk::HostEngine> host;
    novadesk::DiscoveryScanner scanner;
    std::vector<novadesk::RemoteDisplayInfo> displays;

    std::mutex disc_mu;
    std::vector<novadesk::DiscoveredHost> discovered;
    bool disc_dirty = false;
    std::string exe_dir;

    GtkApplication* app = nullptr;
    GtkWindow* main_window = nullptr;
    bool allow_quit = false;
    guint quit_confirm_timer = 0;
    bool sync_switch_guard = false;

    GtkWidget* stack = nullptr;
    GtkWidget* nav_devices_btn = nullptr;
    GtkWidget* nav_host_btn = nullptr;
    GtkWidget* nav_transfers_btn = nullptr;
    GtkWidget* nav_settings_btn = nullptr;
    GtkWidget* file_drawer = nullptr;

    GtkWidget* quit_btn = nullptr;
    GtkWidget* quit_confirm_box = nullptr;

    // Host widgets
    GtkWidget* host_switch = nullptr;
    GtkWidget* host_sub_label = nullptr;
    GtkWidget* host_status_label = nullptr;
    GtkWidget* ip_label = nullptr;
    std::array<GtkWidget*, 6> pin_digits{};
    std::string current_pin;
    GtkWidget* trusted_label = nullptr;
    GtkWidget* conn_client_sub = nullptr;
    GtkWidget* disconnect_btn = nullptr;

    // Telemetry + sparklines
    GtkWidget* metric_res_val = nullptr;
    GtkWidget* metric_fps_val = nullptr;
    GtkWidget* metric_enc_val = nullptr;
    GtkWidget* metric_bw_val = nullptr;
    GtkWidget* spark_disp = nullptr;
    GtkWidget* spark_enc = nullptr;
    GtkWidget* spark_bw = nullptr;
    std::deque<double> disp_hist;
    std::deque<double> enc_hist;
    std::deque<double> bw_hist;

    // Display + Stream controls
    GtkWidget* host_disp_dd = nullptr;
    GtkWidget* host_vdisp_mode_dd = nullptr;
    GtkWidget* host_res_dd = nullptr;
    GtkWidget* host_custom_res_box = nullptr;
    GtkWidget* host_custom_w_entry = nullptr;
    GtkWidget* host_custom_h_entry = nullptr;
    GtkWidget* host_codec_dd = nullptr;
    GtkWidget* host_fps_dd = nullptr;
    GtkWidget* host_bitrate_label = nullptr;
    GtkWidget* host_bitrate_scale = nullptr;
    GtkWidget* host_audio_switch = nullptr;

    // Settings summary labels
    GtkWidget* settings_vdisp_label = nullptr;
    GtkWidget* settings_trusted_label = nullptr;

    // Client / Devices widgets
    GtkWidget* disc_list = nullptr;
    GtkWidget* client_ip_entry = nullptr;
    GtkWidget* client_port_entry = nullptr;
    GtkWidget* client_pin_entry = nullptr;
    GtkWidget* client_codec_dd = nullptr;
    GtkWidget* client_fps_dd = nullptr;
    GtkWidget* client_bitrate_scale = nullptr;
    GtkWidget* client_audio_switch = nullptr;
    GtkWidget* client_status_label = nullptr;

    // File Transfers Drawer
    std::mutex transfers_mu;
    std::vector<TransferRecord> transfers;
    bool transfers_dirty = true;
    GtkWidget* transfers_box = nullptr;
    GtkWidget* drop_btn = nullptr;
    GtkWidget* drawer_hint_label = nullptr;
};

std::string get_self_dir() {
    char buf[4096]{};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        return std::filesystem::path(std::string(buf, static_cast<size_t>(n))).parent_path().string();
    }
    return ".";
}

void set_pin_display(AppState* st, const std::string& pin) {
    st->current_pin = pin;
    for (size_t i = 0; i < 6; ++i) {
        char ch[2] = {(i < pin.size()) ? pin[i] : ' ', '\0'};
        if (st->pin_digits[i]) {
            gtk_label_set_text(GTK_LABEL(st->pin_digits[i]), ch);
        }
    }
}

void push_spark_sample(std::deque<double>& dq, double v) {
    dq.push_back(v);
    while (dq.size() > 24) dq.pop_front();
}

void draw_sparkline(GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer user_data) {
    auto* dq = static_cast<std::deque<double>*>(user_data);
    if (!dq || dq->size() < 2 || width <= 4 || height <= 4) return;

    double mn = *std::min_element(dq->begin(), dq->end());
    double mx = *std::max_element(dq->begin(), dq->end());
    double span = std::max(0.001, mx - mn);

    cairo_set_line_width(cr, 1.3);
    cairo_set_source_rgba(cr, 0.54, 0.59, 0.66, 0.72);
    size_t n = dq->size();
    for (size_t i = 0; i < n; ++i) {
        double x = (static_cast<double>(i) / static_cast<double>(n - 1)) * (width - 2) + 1.0;
        double norm = (span <= 0.002) ? 0.5 : (((*dq)[i] - mn) / span);
        double y = (height - 2) - norm * (height - 4);
        if (i == 0) cairo_move_to(cr, x, y);
        else cairo_line_to(cr, x, y);
    }
    cairo_stroke(cr);
}

void open_path_in_desktop(const std::string& path) {
    std::string target = path.empty() ? novadesk::default_downloads_dir() : path;
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec)) {
        target = std::filesystem::path(target).parent_path().string();
    }
    const char* argv[] = {"xdg-open", target.c_str(), nullptr};
    GError* err = nullptr;
    if (!g_spawn_async(nullptr, const_cast<char**>(argv), nullptr,
                       G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
        if (err) g_error_free(err);
    }
}

void seed_recent_downloads(AppState* st) {
    std::string dl = novadesk::default_downloads_dir();
    std::error_code ec;
    if (!std::filesystem::is_directory(dl, ec)) return;

    struct Item {
        std::string name;
        std::string full;
        uint64_t size;
        std::filesystem::file_time_type mtime;
    };
    std::vector<Item> items;
    for (const auto& entry : std::filesystem::directory_iterator(dl, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string nm = entry.path().filename().string();
        if (nm.empty() || nm[0] == '.') continue;
        uint64_t sz = entry.file_size(ec);
        auto mt = entry.last_write_time(ec);
        items.push_back(Item{nm, entry.path().string(), sz, mt});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.mtime > b.mtime;
    });

    std::lock_guard<std::mutex> lk(st->transfers_mu);
    size_t limit = std::min<size_t>(items.size(), 3);
    for (size_t i = 0; i < limit; ++i) {
        TransferRecord tr;
        tr.transfer_id = static_cast<uint32_t>(i + 1);
        tr.filename = items[i].name;
        tr.full_path = items[i].full;
        tr.incoming = true;
        tr.bytes_done = items[i].size;
        tr.total_bytes = items[i].size;
        tr.completed = true;
        st->transfers.push_back(std::move(tr));
    }
    st->transfers_dirty = true;
}

void handle_file_transfer_event(AppState* st, const novadesk::FileTransferEvent& ev) {
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(st->transfers_mu);
    for (auto& r : st->transfers) {
        if (r.transfer_id == ev.transfer_id && r.incoming == ev.incoming && !r.completed && !r.failed) {
            if (!ev.filename.empty()) r.filename = ev.filename;
            if (!ev.full_path.empty()) r.full_path = ev.full_path;
            r.bytes_done = ev.bytes_done;
            if (ev.total_bytes > 0) r.total_bytes = ev.total_bytes;
            r.completed = ev.completed;
            r.failed = ev.failed;
            double dt = std::chrono::duration<double>(now - r.last_ts).count();
            if (dt >= 0.2 && ev.bytes_done >= r.last_bytes) {
                r.speed_mbps = (static_cast<double>(ev.bytes_done - r.last_bytes) / (1024.0 * 1024.0)) / dt;
                r.last_ts = now;
                r.last_bytes = ev.bytes_done;
            }
            st->transfers_dirty = true;
            return;
        }
    }
    TransferRecord nr;
    nr.transfer_id = ev.transfer_id;
    nr.filename = ev.filename.empty() ? "file" : ev.filename;
    nr.full_path = ev.full_path;
    nr.incoming = ev.incoming;
    nr.bytes_done = ev.bytes_done;
    nr.total_bytes = ev.total_bytes;
    nr.completed = ev.completed;
    nr.failed = ev.failed;
    nr.last_ts = now;
    nr.last_bytes = ev.bytes_done;
    st->transfers.insert(st->transfers.begin(), std::move(nr));
    if (st->transfers.size() > 12) st->transfers.resize(12);
    st->transfers_dirty = true;
}

void spawn_client_process(AppState* st, const std::string& ip, const std::string& port,
                          const std::string& pin) {
    if (ip.empty() || pin.empty()) {
        gtk_label_set_text(GTK_LABEL(st->client_status_label), "Enter target IP and 6-digit PIN.");
        return;
    }
    std::string client_bin = (std::filesystem::path(st->exe_dir) / "ragudesk-client").string();
    if (!std::filesystem::exists(client_bin)) {
        std::string alt = (std::filesystem::path(st->exe_dir) / "novadesk-client-1.2").string();
        client_bin = std::filesystem::exists(alt) ? alt : "ragudesk-client";
    }

    guint codec_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->client_codec_dd));
    guint fps_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->client_fps_dd));
    int fps_vals[4] = {30, 60, 75, 120};
    int fps = fps_vals[fps_idx < 4 ? fps_idx : 1];
    int mbps = static_cast<int>(gtk_range_get_value(GTK_RANGE(st->client_bitrate_scale)));
    bool audio = gtk_switch_get_active(GTK_SWITCH(st->client_audio_switch));

    std::string fps_s = std::to_string(fps);
    std::string mbps_s = std::to_string(mbps);
    const char* codec_s = (codec_idx == 1) ? "hevc" : "h264";

    std::vector<const char*> argv = {
        client_bin.c_str(), ip.c_str(), "--port", port.c_str(), "--pin", pin.c_str(),
        "--fps", fps_s.c_str(), "--bitrate", mbps_s.c_str(), "--codec", codec_s
    };
    if (!audio) argv.push_back("--no-audio");
    argv.push_back(nullptr);

    GError* err = nullptr;
    if (!g_spawn_async(nullptr, const_cast<char**>(argv.data()), nullptr,
                       G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
        std::string msg = err ? err->message : "Failed to launch ragudesk-client";
        if (err) g_error_free(err);
        gtk_label_set_text(GTK_LABEL(st->client_status_label), msg.c_str());
    } else {
        std::string msg = "Launched SDL3 viewer -> " + ip + ":" + port;
        gtk_label_set_text(GTK_LABEL(st->client_status_label), msg.c_str());
    }
}

void resolve_host_override(AppState* st, uint16_t& out_w, uint16_t& out_h) {
    static constexpr uint16_t kPresets[13][2] = {
        {0, 0},
        {1280, 800},
        {1440, 900},
        {1600, 1000},
        {1680, 1050},
        {1920, 1080},
        {1920, 1200},
        {2048, 1280},
        {2560, 1440},
        {2560, 1600},
        {2880, 1800},
        {3440, 1440},
        {3840, 2160},
    };
    out_w = 0;
    out_h = 0;
    if (!st->host_res_dd) return;
    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_res_dd));
    if (idx < 13) {
        out_w = kPresets[idx][0];
        out_h = kPresets[idx][1];
    } else if (st->host_custom_w_entry && st->host_custom_h_entry) {
        int cw = std::atoi(gtk_editable_get_text(GTK_EDITABLE(st->host_custom_w_entry)));
        int ch = std::atoi(gtk_editable_get_text(GTK_EDITABLE(st->host_custom_h_entry)));
        if (cw > 0 && ch > 0) {
            out_w = static_cast<uint16_t>(std::clamp(cw, 1, 65535));
            out_h = static_cast<uint16_t>(std::clamp(ch, 1, 65535));
            novadesk::sanitize_stream_resolution(out_w, out_h);
        }
    }
}

void on_host_res_changed(GObject*, GParamSpec*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (!st->host_res_dd) return;
    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_res_dd));
    bool is_custom = (idx == 13);
    if (st->host_custom_res_box) {
        gtk_widget_set_visible(st->host_custom_res_box, is_custom ? TRUE : FALSE);
    }
    if (!is_custom && st->host && st->host->is_running()) {
        uint16_t w = 0, h = 0;
        resolve_host_override(st, w, h);
        st->host->set_resolution_override(w, h);
    }
}

void on_host_custom_apply_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    uint16_t w = 0, h = 0;
    resolve_host_override(st, w, h);
    if (w > 0 && h > 0) {
        gtk_editable_set_text(GTK_EDITABLE(st->host_custom_w_entry), std::to_string(w).c_str());
        gtk_editable_set_text(GTK_EDITABLE(st->host_custom_h_entry), std::to_string(h).c_str());
        if (st->host && st->host->is_running()) {
            st->host->set_resolution_override(w, h);
        }
    }
}

void on_host_bitrate_changed(GtkRange* range, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    int mbps = static_cast<int>(gtk_range_get_value(range) + 0.5);
    if (st->host_bitrate_label) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Bitrate (%d Mbps)", mbps);
        gtk_label_set_text(GTK_LABEL(st->host_bitrate_label), buf);
    }
}

void set_status_pill(GtkWidget* lbl, const char* text, bool live) {
    if (!lbl) return;
    gtk_label_set_text(GTK_LABEL(lbl), text);
    gtk_widget_remove_css_class(lbl, live ? "pill-idle" : "pill-live");
    gtk_widget_add_css_class(lbl, live ? "pill-live" : "pill-idle");
}

void start_or_stop_host(AppState* st, bool enable) {
    if (!enable) {
        if (st->host) st->host->stop();
        st->host.reset();
        set_status_pill(st->host_status_label, "● Offline", false);
        if (st->conn_client_sub) {
            gtk_label_set_text(GTK_LABEL(st->conn_client_sub), "Host stopped.");
        }
        if (st->disconnect_btn) gtk_widget_set_sensitive(st->disconnect_btn, FALSE);
        if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), "Offline");
        if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), "—");
        if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), "—");
        if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), "—");
        return;
    }

    auto backend = novadesk::create_linux_host_backend(false);
    auto enc = std::make_unique<novadesk::FFmpegVideoEncoder>();
    auto aud = std::make_unique<novadesk::PulseAudioCapture>();

    st->host = std::make_unique<novadesk::HostEngine>(
        std::move(backend.capture), std::move(enc), std::move(backend.input),
        std::move(aud), std::move(backend.clipboard));
    st->host->on_file_transfer = [st](const novadesk::FileTransferEvent& ev) {
        handle_file_transfer_event(st, ev);
    };

    novadesk::HostOptions opts;
    opts.os_name = "linux";
    opts.pin = st->current_pin.empty() ? novadesk::load_or_create_host_pin() : st->current_pin;
    opts.display_index = static_cast<uint16_t>(gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_disp_dd)));
    int fps_vals[4] = {30, 60, 75, 120};
    guint fps_idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_fps_dd));
    opts.default_fps = static_cast<uint16_t>(fps_vals[fps_idx < 4 ? fps_idx : 1]);
    opts.default_bitrate_kbps =
        static_cast<uint32_t>(gtk_range_get_value(GTK_RANGE(st->host_bitrate_scale)) * 1000);
    guint cidx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_codec_dd));
    if (cidx == 1) {
        opts.default_codec = novadesk::VideoCodec::HEVC;
        opts.prefer_hw = true;
    } else if (cidx == 2) {
        opts.default_codec = novadesk::VideoCodec::H264;
        opts.prefer_hw = false;
    } else {
        opts.default_codec = novadesk::VideoCodec::H264;
        opts.prefer_hw = true;
    }
    opts.enable_audio = gtk_switch_get_active(GTK_SWITCH(st->host_audio_switch));
    if (st->host_vdisp_mode_dd) {
        guint vidx = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_vdisp_mode_dd));
        if (vidx == 1) opts.virtual_display_mode = 1;
        else if (vidx == 2) opts.virtual_display_mode = 0;
        else opts.virtual_display_mode = 2;
    }
    resolve_host_override(st, opts.override_width, opts.override_height);

    opts.tcp_port = novadesk::kControlPort;
    opts.udp_port = novadesk::kMediaPort;
    bool started = st->host->start(opts);
    if (!started) {
        opts.tcp_port = 47995;
        opts.udp_port = 47996;
        started = st->host->start(opts);
    }

    if (started) {
        auto ips = novadesk::get_local_lan_ips();
        std::string lan = ips.empty() ? std::string("127.0.0.1") : ips[0];
        std::string sub = lan + " · ~/Downloads/RaguDesk";
        if (st->ip_label) gtk_label_set_text(GTK_LABEL(st->ip_label), sub.c_str());
        if (st->host_sub_label) gtk_label_set_text(GTK_LABEL(st->host_sub_label), sub.c_str());

        std::string pill = "● Online : " + std::to_string(opts.tcp_port);
        set_status_pill(st->host_status_label, pill.c_str(), true);
    } else {
        st->host.reset();
        st->sync_switch_guard = true;
        if (st->host_switch) gtk_switch_set_active(GTK_SWITCH(st->host_switch), FALSE);
        st->sync_switch_guard = false;
        set_status_pill(st->host_status_label, "● Port Busy", false);
    }
}

gboolean on_host_switch_state(GtkSwitch*, gboolean state, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->sync_switch_guard) return FALSE;
    start_or_stop_host(st, state != FALSE);
    return FALSE;
}

void on_regen_pin_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    std::string np = novadesk::generate_random_pin();
    novadesk::save_host_pin(np);
    set_pin_display(st, np);
    if (st->host) st->host->set_pin(np);
}

void on_revoke_paired_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host) st->host->revoke_trusted_clients();
    else novadesk::clear_trusted_clients();
    if (st->trusted_label) gtk_label_set_text(GTK_LABEL(st->trusted_label), "0 paired devices");
    if (st->settings_trusted_label) gtk_label_set_text(GTK_LABEL(st->settings_trusted_label), "0 paired devices");
}

void on_copy_pin_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GdkClipboard* cb = gdk_display_get_clipboard(gdk_display_get_default());
    gdk_clipboard_set_text(cb, st->current_pin.c_str());
}

void on_disconnect_client_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host) st->host->disconnect_client();
}

void on_connect_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    spawn_client_process(
        st,
        gtk_editable_get_text(GTK_EDITABLE(st->client_ip_entry)),
        gtk_editable_get_text(GTK_EDITABLE(st->client_port_entry)),
        gtk_editable_get_text(GTK_EDITABLE(st->client_pin_entry)));
}

void on_refresh_disc_clicked(GtkButton*, gpointer user_data) {
    static_cast<AppState*>(user_data)->scanner.send_probe();
}

void on_disc_row_activated(GtkListBox*, GtkListBoxRow* row, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (!row) return;
    const char* ip = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "host-ip"));
    const char* port = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "host-port"));
    if (ip) gtk_editable_set_text(GTK_EDITABLE(st->client_ip_entry), ip);
    if (port) gtk_editable_set_text(GTK_EDITABLE(st->client_port_entry), port);
    gtk_widget_grab_focus(st->client_pin_entry);
}

void set_active_nav(AppState* st, GtkWidget* active_btn) {
    GtkWidget* btns[3] = {st->nav_devices_btn, st->nav_host_btn, st->nav_settings_btn};
    for (GtkWidget* b : btns) {
        if (!b) continue;
        if (b == active_btn) gtk_widget_add_css_class(b, "nav-active");
        else gtk_widget_remove_css_class(b, "nav-active");
    }
}

void on_nav_devices(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "devices");
    set_active_nav(st, st->nav_devices_btn);
}

void on_nav_host(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "host");
    set_active_nav(st, st->nav_host_btn);
}

void on_nav_transfers(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    if (!st->file_drawer) return;
    bool vis = gtk_widget_get_visible(st->file_drawer);
    gtk_widget_set_visible(st->file_drawer, vis ? FALSE : TRUE);
}

void on_nav_settings(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "settings");
    set_active_nav(st, st->nav_settings_btn);
}

void on_close_drawer_clicked(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    if (st->file_drawer) gtk_widget_set_visible(st->file_drawer, FALSE);
}

void on_open_downloads_clicked(GtkButton*, gpointer) {
    open_path_in_desktop(novadesk::default_downloads_dir());
}

void on_open_transfer_folder_clicked(GtkButton* btn, gpointer) {
    const char* p = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "folder-path"));
    open_path_in_desktop(p ? std::string(p) : novadesk::default_downloads_dir());
}

void send_local_path_if_ready(AppState* st, const std::string& path) {
    if (!st->host || !st->host->is_running() || !st->host->stats().client_connected) {
        if (st->drawer_hint_label) {
            gtk_label_set_text(GTK_LABEL(st->drawer_hint_label), "Connect a client first to send files.");
        }
        return;
    }
    if (st->host->send_file_to_client(path)) {
        if (st->drawer_hint_label) {
            gtk_label_set_text(GTK_LABEL(st->drawer_hint_label), "Sending file over E2EE channel...");
        }
    } else if (st->drawer_hint_label) {
        gtk_label_set_text(GTK_LABEL(st->drawer_hint_label), "Select a regular file to send.");
    }
}

gboolean on_files_dropped(GtkDropTarget*, const GValue* value, double, double, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    gtk_widget_remove_css_class(st->drop_btn, "drop-hover");
    if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
        auto* fl = static_cast<GdkFileList*>(g_value_get_boxed(value));
        GSList* files = fl ? gdk_file_list_get_files(fl) : nullptr;
        for (GSList* l = files; l != nullptr; l = l->next) {
            char* p = g_file_get_path(G_FILE(l->data));
            if (p) {
                send_local_path_if_ready(st, p);
                g_free(p);
            }
        }
        g_slist_free(files);
        return TRUE;
    }
    return FALSE;
}

GdkDragAction on_drop_enter(GtkDropTarget*, double, double, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->drop_btn) gtk_widget_add_css_class(st->drop_btn, "drop-hover");
    return GDK_ACTION_COPY;
}

void on_drop_leave(GtkDropTarget*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->drop_btn) gtk_widget_remove_css_class(st->drop_btn, "drop-hover");
}

void on_file_dialog_done(GObject* source, GAsyncResult* res, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GtkFileDialog* dlg = GTK_FILE_DIALOG(source);
    GError* err = nullptr;
    GFile* file = gtk_file_dialog_open_finish(dlg, res, &err);
    if (err) g_error_free(err);
    if (file) {
        char* p = g_file_get_path(file);
        if (p) {
            send_local_path_if_ready(st, p);
            g_free(p);
        }
        g_object_unref(file);
    }
}

void on_drop_zone_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GtkFileDialog* dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Send File to Connected Client");
    gtk_file_dialog_open(dlg, st->main_window, nullptr, on_file_dialog_done, st);
    g_object_unref(dlg);
}

std::string format_bytes(uint64_t b) {
    char buf[32];
    if (b < 1024ULL) std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(b));
    else if (b < 1024ULL * 1024ULL) std::snprintf(buf, sizeof(buf), "%.1f KB", b / 1024.0);
    else if (b < 1024ULL * 1024ULL * 1024ULL) std::snprintf(buf, sizeof(buf), "%.1f MB", b / (1024.0 * 1024.0));
    else std::snprintf(buf, sizeof(buf), "%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

void rebuild_transfers_list(AppState* st, const std::vector<TransferRecord>& list) {
    if (!st->transfers_box) return;
    GtkWidget* child = gtk_widget_get_first_child(st->transfers_box);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_box_remove(GTK_BOX(st->transfers_box), child);
        child = next;
    }

    if (list.empty()) {
        GtkWidget* empty = gtk_label_new("No recent transfers yet.\nReceived files appear here automatically.");
        gtk_widget_add_css_class(empty, "subtitle");
        gtk_label_set_wrap(GTK_LABEL(empty), TRUE);
        gtk_widget_set_halign(empty, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(st->transfers_box), empty);
        return;
    }

    for (const auto& t : list) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(row, "transfer-row");

        // Top line: arrow + filename + size/speed
        GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* arr = gtk_label_new(t.incoming ? "↓" : "↑");
        gtk_widget_add_css_class(arr, t.incoming ? "t-arrow-in" : "t-arrow-out");

        GtkWidget* fname = gtk_label_new(t.filename.c_str());
        gtk_widget_add_css_class(fname, "t-name");
        gtk_label_set_ellipsize(GTK_LABEL(fname), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_hexpand(fname, TRUE);
        gtk_widget_set_halign(fname, GTK_ALIGN_START);

        char sp_buf[32];
        if (!t.completed && !t.failed && t.speed_mbps > 0.05) {
            std::snprintf(sp_buf, sizeof(sp_buf), "%.1f MB/s", t.speed_mbps);
        } else {
            std::snprintf(sp_buf, sizeof(sp_buf), "%s", format_bytes(t.total_bytes).c_str());
        }
        GtkWidget* speed = gtk_label_new(sp_buf);
        gtk_widget_add_css_class(speed, "t-speed");

        gtk_box_append(GTK_BOX(top), arr);
        gtk_box_append(GTK_BOX(top), fname);
        gtk_box_append(GTK_BOX(top), speed);
        gtk_box_append(GTK_BOX(row), top);

        // Progress bar
        double frac = t.completed ? 1.0 : ((t.total_bytes > 0) ? static_cast<double>(t.bytes_done) / static_cast<double>(t.total_bytes) : 0.0);
        frac = std::clamp(frac, 0.0, 1.0);
        GtkWidget* pb = gtk_progress_bar_new();
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(pb), frac);
        gtk_box_append(GTK_BOX(row), pb);

        // Bottom status + Open Folder button
        GtkWidget* bot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* status = nullptr;
        if (t.failed) {
            status = gtk_label_new("Transfer failed");
            gtk_widget_add_css_class(status, "t-fail");
        } else if (t.completed) {
            status = gtk_label_new("✓ 100% Completed");
            gtk_widget_add_css_class(status, "t-ok");
        } else {
            char pbuf[32];
            std::snprintf(pbuf, sizeof(pbuf), "%.0f%% transferring", frac * 100.0);
            status = gtk_label_new(pbuf);
            gtk_widget_add_css_class(status, "subtitle");
        }
        gtk_widget_set_hexpand(status, TRUE);
        gtk_widget_set_halign(status, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(bot), status);

        if (t.completed) {
            GtkWidget* open_btn = gtk_button_new_with_label("Open Folder");
            gtk_widget_add_css_class(open_btn, "action-btn");
            g_object_set_data_full(G_OBJECT(open_btn), "folder-path",
                                   g_strdup(t.full_path.c_str()), g_free);
            g_signal_connect(open_btn, "clicked", G_CALLBACK(on_open_transfer_folder_clicked), st);
            gtk_box_append(GTK_BOX(bot), open_btn);
        }
        gtk_box_append(GTK_BOX(row), bot);
        gtk_box_append(GTK_BOX(st->transfers_box), row);
    }
}

gboolean on_ui_tick(gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host && st->host->is_running()) {
        auto hs = st->host->stats();
        if (st->disconnect_btn) {
            gtk_widget_set_sensitive(st->disconnect_btn, hs.client_connected ? TRUE : FALSE);
        }
        if (hs.client_connected) {
            char buf[64];
            if (hs.width > 0 && hs.height > 0) {
                std::snprintf(buf, sizeof(buf), "%ux%u", hs.width, hs.height);
            } else {
                std::snprintf(buf, sizeof(buf), "Active");
            }
            if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), buf);

            std::snprintf(buf, sizeof(buf), "%u FPS", hs.current_fps);
            if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), buf);

            double enc_ms = hs.encode_us / 1000.0;
            std::snprintf(buf, sizeof(buf), "%.1f ms", enc_ms);
            if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), buf);

            double mbps = hs.bitrate_kbps / 1000.0;
            std::snprintf(buf, sizeof(buf), "%.1f Mbps", mbps);
            if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), buf);

            push_spark_sample(st->disp_hist, static_cast<double>(hs.current_fps));
            push_spark_sample(st->enc_hist, enc_ms);
            push_spark_sample(st->bw_hist, mbps);
            if (st->spark_disp) gtk_widget_queue_draw(st->spark_disp);
            if (st->spark_enc) gtk_widget_queue_draw(st->spark_enc);
            if (st->spark_bw) gtk_widget_queue_draw(st->spark_bw);

            std::string cstr = hs.client_addr + (hs.encoder_name.empty() ? "" : (" · " + hs.encoder_name));
            if (st->conn_client_sub) gtk_label_set_text(GTK_LABEL(st->conn_client_sub), cstr.c_str());
        } else {
            if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), "Standby");
            if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), "—");
            if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), "—");
            if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), "—");
            if (st->conn_client_sub) {
                gtk_label_set_text(GTK_LABEL(st->conn_client_sub), "Waiting for incoming connection...");
            }
        }
    }

    auto tc = novadesk::list_trusted_clients();
    std::string tstr = std::to_string(tc.size()) + (tc.size() == 1 ? " paired device" : " paired devices");
    if (st->trusted_label) gtk_label_set_text(GTK_LABEL(st->trusted_label), tstr.c_str());
    if (st->settings_trusted_label) gtk_label_set_text(GTK_LABEL(st->settings_trusted_label), tstr.c_str());

    if (st->settings_vdisp_label) {
        if (novadesk::detect_linux_display_backend() == novadesk::LinuxDisplayBackend::Wayland) {
            gtk_label_set_text(GTK_LABEL(st->settings_vdisp_label), "Wayland (PipeWire + Portal)");
        } else {
            bool vkms_loaded = std::filesystem::exists("/sys/module/vkms");
            gtk_label_set_text(GTK_LABEL(st->settings_vdisp_label),
                               vkms_loaded ? "VKMS Active (CVT-RBv2 exact)" : "VKMS Helper Ready");
        }
    }

    // Discovered LAN hosts
    std::vector<novadesk::DiscoveredHost> hosts_copy;
    bool d_dirty = false;
    {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        if (st->disc_dirty) {
            hosts_copy = st->discovered;
            st->disc_dirty = false;
            d_dirty = true;
        }
    }
    if (d_dirty && st->disc_list) {
        GtkWidget* child = gtk_widget_get_first_child(st->disc_list);
        while (child) {
            GtkWidget* next = gtk_widget_get_next_sibling(child);
            gtk_list_box_remove(GTK_LIST_BOX(st->disc_list), child);
            child = next;
        }
        for (const auto& h : hosts_copy) {
            GtkWidget* row = gtk_list_box_row_new();
            char line[256];
            std::snprintf(line, sizeof(line), "%s (%s)   ·   %s:%u   ·   %ux%u   ·   %s",
                          h.hostname.c_str(), h.os_name.c_str(),
                          h.ip.c_str(), h.tcp_port, h.width, h.height, h.encoder.c_str());
            GtkWidget* lbl = gtk_label_new(line);
            gtk_widget_add_css_class(lbl, "mono-info");
            gtk_widget_set_halign(lbl, GTK_ALIGN_START);
            gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), lbl);
            g_object_set_data_full(G_OBJECT(row), "host-ip", g_strdup(h.ip.c_str()), g_free);
            g_object_set_data_full(G_OBJECT(row), "host-port",
                                   g_strdup(std::to_string(h.tcp_port).c_str()), g_free);
            gtk_list_box_append(GTK_LIST_BOX(st->disc_list), row);
        }
    }

    // Transfers list
    std::vector<TransferRecord> t_copy;
    bool t_dirty = false;
    {
        std::lock_guard<std::mutex> lk(st->transfers_mu);
        if (st->transfers_dirty) {
            t_copy = st->transfers;
            st->transfers_dirty = false;
            t_dirty = true;
        }
    }
    if (t_dirty) {
        rebuild_transfers_list(st, t_copy);
    }

    return G_SOURCE_CONTINUE;
}

GtkWidget* make_labeled_row(const char* label_txt, GtkWidget* control, GtkWidget** out_lbl = nullptr) {
    GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* lbl = gtk_label_new(label_txt);
    gtk_widget_add_css_class(lbl, "field-lbl");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_box_append(GTK_BOX(hbox), lbl);
    gtk_box_append(GTK_BOX(hbox), control);
    if (out_lbl) *out_lbl = lbl;
    return hbox;
}

GtkWidget* make_telemetry_col(const char* title, const char* init_val,
                              std::deque<double>* spark_buf,
                              GtkWidget** out_val_lbl, GtkWidget** out_spark_da) {
    GtkWidget* col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);

    GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* k = gtk_label_new(title);
    gtk_widget_add_css_class(k, "section-k");
    gtk_widget_set_halign(k, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(top), k);

    if (spark_buf) {
        GtkWidget* da = gtk_drawing_area_new();
        gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(da), 42);
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(da), 14);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(da), draw_sparkline, spark_buf, nullptr);
        gtk_widget_set_valign(da, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(top), da);
        if (out_spark_da) *out_spark_da = da;
    }

    GtkWidget* v = gtk_label_new(init_val);
    gtk_widget_add_css_class(v, "metric-v");
    gtk_widget_set_halign(v, GTK_ALIGN_START);

    gtk_box_append(GTK_BOX(col), top);
    gtk_box_append(GTK_BOX(col), v);
    if (out_val_lbl) *out_val_lbl = v;
    return col;
}

GtkWidget* make_nav_button(const char* label, const char* icon_name, GCallback cb, AppState* st) {
    GtkWidget* btn = gtk_button_new();
    gtk_widget_add_css_class(btn, "nav-btn");
    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* ico = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(ico), 15);
    GtkWidget* lbl = gtk_label_new(label);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(row), ico);
    gtk_box_append(GTK_BOX(row), lbl);
    gtk_button_set_child(GTK_BUTTON(btn), row);
    g_signal_connect(btn, "clicked", cb, st);
    return btn;
}

void send_background_notification() {
    const char* argv[] = {
        "notify-send",
        "-a", "RaguDesk 1.2",
        "RaguDesk sigue en segundo plano",
        "Tu sesión remota sigue activa. Haz clic en RD en la barra superior para reabrir la ventana.",
        nullptr
    };
    GError* err = nullptr;
    if (!g_spawn_async(nullptr, const_cast<char**>(argv), nullptr,
                       G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
        if (err) g_error_free(err);
    }
}

void reset_quit_confirm(AppState* st) {
    if (!st) return;
    if (st->quit_confirm_timer) {
        g_source_remove(st->quit_confirm_timer);
        st->quit_confirm_timer = 0;
    }
    if (st->quit_confirm_box) gtk_widget_set_visible(st->quit_confirm_box, FALSE);
    if (st->quit_btn) gtk_widget_set_visible(st->quit_btn, TRUE);
}

gboolean on_quit_confirm_timeout(gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->quit_confirm_timer = 0;
    reset_quit_confirm(st);
    return G_SOURCE_REMOVE;
}

void perform_real_quit(AppState* st) {
    if (!st) return;
    reset_quit_confirm(st);
    st->allow_quit = true;
    if (st->app) g_application_quit(G_APPLICATION(st->app));
}

void on_quit_btn_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    bool client_active = (st->host && st->host->is_running() && st->host->stats().client_connected);
    if (client_active && st->quit_confirm_box && st->quit_btn) {
        gtk_widget_set_visible(st->quit_btn, FALSE);
        gtk_widget_set_visible(st->quit_confirm_box, TRUE);
        if (st->quit_confirm_timer) g_source_remove(st->quit_confirm_timer);
        st->quit_confirm_timer = g_timeout_add_seconds(8, on_quit_confirm_timeout, st);
        return;
    }
    perform_real_quit(st);
}

void on_quit_confirm_yes(GtkButton*, gpointer user_data) {
    perform_real_quit(static_cast<AppState*>(user_data));
}

void on_quit_confirm_cancel(GtkButton*, gpointer user_data) {
    reset_quit_confirm(static_cast<AppState*>(user_data));
}

void on_window_destroy(GtkWidget*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->quit_confirm_timer) {
        g_source_remove(st->quit_confirm_timer);
        st->quit_confirm_timer = 0;
    }
    st->main_window = nullptr;
    st->quit_btn = nullptr;
    st->quit_confirm_box = nullptr;
}

gboolean on_window_close_request(GtkWindow* win, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    bool host_active = (st->host && st->host->is_running()) ||
                       (st->host_switch && gtk_switch_get_active(GTK_SWITCH(st->host_switch)));
    if (!st->allow_quit && host_active) {
        reset_quit_confirm(st);
        gtk_widget_set_visible(GTK_WIDGET(win), FALSE);
        send_background_notification();
        return TRUE;
    }
    return FALSE;
}

void on_activate(GtkApplication* app, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->app = app;

    if (st->main_window != nullptr) {
        reset_quit_confirm(st);
        gtk_widget_set_visible(GTK_WIDGET(st->main_window), TRUE);
        gtk_window_present(st->main_window);
        return;
    }

    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, kObsidianCoralCss);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget* win = gtk_application_window_new(app);
    st->main_window = GTK_WINDOW(win);
    gtk_window_set_title(GTK_WINDOW(win), "RaguDesk 1.2");
    gtk_window_set_default_size(GTK_WINDOW(win), 1120, 645);
    g_signal_connect(win, "close-request", G_CALLBACK(on_window_close_request), st);
    g_signal_connect(win, "destroy", G_CALLBACK(on_window_destroy), st);

    GtkWidget* shell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    // ================= 1. LEFT SIDEBAR (214px) =================
    GtkWidget* sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(sidebar, "sidebar");
    gtk_widget_set_size_request(sidebar, 214, -1);

    GtkWidget* brand_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* badge = gtk_label_new("RD");
    gtk_widget_add_css_class(badge, "brand-badge");
    gtk_label_set_xalign(GTK_LABEL(badge), 0.5f);
    GtkWidget* brand_nm = gtk_label_new("ragudesk");
    gtk_widget_add_css_class(brand_nm, "brand-name");
    GtkWidget* ver_tag = gtk_label_new("1.2");
    gtk_widget_add_css_class(ver_tag, "brand-ver");
    gtk_box_append(GTK_BOX(brand_row), badge);
    gtk_box_append(GTK_BOX(brand_row), brand_nm);
    gtk_box_append(GTK_BOX(brand_row), ver_tag);

    GtkWidget* bsub = gtk_label_new("Native Remote Desktop");
    gtk_widget_add_css_class(bsub, "brand-sub");
    gtk_widget_set_halign(bsub, GTK_ALIGN_START);
    gtk_widget_set_margin_bottom(bsub, 8);

    st->nav_devices_btn = make_nav_button("Devices", "computer-symbolic", G_CALLBACK(on_nav_devices), st);
    st->nav_host_btn = make_nav_button("Host", "video-display-symbolic", G_CALLBACK(on_nav_host), st);
    gtk_widget_add_css_class(st->nav_host_btn, "nav-active");
    st->nav_transfers_btn = make_nav_button("File Transfers", "folder-symbolic", G_CALLBACK(on_nav_transfers), st);
    st->nav_settings_btn = make_nav_button("Settings", "emblem-system-symbolic", G_CALLBACK(on_nav_settings), st);

    GtkWidget* nav_spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(nav_spacer, TRUE);

    st->quit_btn = gtk_button_new_with_label("Stop Server & Exit");
    gtk_widget_add_css_class(st->quit_btn, "quit-btn");
    g_signal_connect(st->quit_btn, "clicked", G_CALLBACK(on_quit_btn_clicked), st);

    st->quit_confirm_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(st->quit_confirm_box, "quit-confirm");
    GtkWidget* warn_lbl = gtk_label_new("Active client session.\nStop server & quit?");
    gtk_widget_add_css_class(warn_lbl, "quit-warn");
    gtk_widget_set_halign(warn_lbl, GTK_ALIGN_START);
    gtk_label_set_wrap(GTK_LABEL(warn_lbl), TRUE);
    GtkWidget* qc_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(qc_btns), TRUE);
    GtkWidget* qc_yes = gtk_button_new_with_label("Quit");
    gtk_widget_add_css_class(qc_yes, "primary-btn");
    g_signal_connect(qc_yes, "clicked", G_CALLBACK(on_quit_confirm_yes), st);
    GtkWidget* qc_no = gtk_button_new_with_label("Cancel");
    gtk_widget_add_css_class(qc_no, "action-btn");
    g_signal_connect(qc_no, "clicked", G_CALLBACK(on_quit_confirm_cancel), st);
    gtk_box_append(GTK_BOX(qc_btns), qc_yes);
    gtk_box_append(GTK_BOX(qc_btns), qc_no);
    gtk_box_append(GTK_BOX(st->quit_confirm_box), warn_lbl);
    gtk_box_append(GTK_BOX(st->quit_confirm_box), qc_btns);
    gtk_widget_set_visible(st->quit_confirm_box, FALSE);

    GtkWidget* footer = gtk_label_new("ChaCha20 · VAAPI · X11 / Wayland");
    gtk_widget_add_css_class(footer, "footer-cap");
    gtk_widget_set_halign(footer, GTK_ALIGN_START);

    gtk_box_append(GTK_BOX(sidebar), brand_row);
    gtk_box_append(GTK_BOX(sidebar), bsub);
    gtk_box_append(GTK_BOX(sidebar), st->nav_devices_btn);
    gtk_box_append(GTK_BOX(sidebar), st->nav_host_btn);
    gtk_box_append(GTK_BOX(sidebar), st->nav_transfers_btn);
    gtk_box_append(GTK_BOX(sidebar), st->nav_settings_btn);
    gtk_box_append(GTK_BOX(sidebar), nav_spacer);
    gtk_box_append(GTK_BOX(sidebar), st->quit_btn);
    gtk_box_append(GTK_BOX(sidebar), st->quit_confirm_box);
    gtk_box_append(GTK_BOX(sidebar), footer);

    // ================= 2. CENTER WORKSPACE =================
    st->stack = gtk_stack_new();
    gtk_widget_set_hexpand(st->stack, TRUE);
    gtk_widget_set_vexpand(st->stack, TRUE);

    // ---------- HOST PAGE ----------
    GtkWidget* host_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(host_page, 18);
    gtk_widget_set_margin_bottom(host_page, 16);
    gtk_widget_set_margin_start(host_page, 22);
    gtk_widget_set_margin_end(host_page, 22);

    auto ips = novadesk::get_local_lan_ips();
    std::string ip_str = (ips.empty() ? std::string("127.0.0.1") : ips[0]) + " · ~/Downloads/RaguDesk";

    // Header
    GtkWidget* hp_hdr_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    GtkWidget* hp_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* hp_title = gtk_label_new("Linux Host");
    gtk_widget_add_css_class(hp_title, "page-title");
    st->host_status_label = gtk_label_new("● Offline");
    gtk_widget_add_css_class(st->host_status_label, "pill-idle");
    gtk_box_append(GTK_BOX(hp_top), hp_title);
    gtk_box_append(GTK_BOX(hp_top), st->host_status_label);

    st->host_sub_label = gtk_label_new(ip_str.c_str());
    gtk_widget_add_css_class(st->host_sub_label, "mono-info");
    gtk_widget_set_halign(st->host_sub_label, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(hp_hdr_box), hp_top);
    gtk_box_append(GTK_BOX(hp_hdr_box), st->host_sub_label);
    gtk_box_append(GTK_BOX(host_page), hp_hdr_box);

    // Glowing ACCESS PIN Hero Card
    GtkWidget* pin_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 11);
    gtk_widget_add_css_class(pin_card, "pin-hero-card");

    GtkWidget* pin_k = gtk_label_new("ACCESS PIN");
    gtk_widget_add_css_class(pin_k, "section-k");
    gtk_widget_set_halign(pin_k, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(pin_card), pin_k);

    GtkWidget* pin_mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* keycaps_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    std::string init_pin = novadesk::load_or_create_host_pin();
    for (size_t i = 0; i < 6; ++i) {
        GtkWidget* d = gtk_label_new("0");
        gtk_widget_add_css_class(d, "pin-keycap");
        gtk_label_set_xalign(GTK_LABEL(d), 0.5f);
        st->pin_digits[i] = d;
        gtk_box_append(GTK_BOX(keycaps_box), d);
    }
    set_pin_display(st, init_pin);

    GtkWidget* pin_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(pin_spacer, TRUE);

    GtkWidget* copy_btn = gtk_button_new_with_label("Copy");
    gtk_widget_add_css_class(copy_btn, "action-btn");
    g_signal_connect(copy_btn, "clicked", G_CALLBACK(on_copy_pin_clicked), st);

    GtkWidget* regen_btn = gtk_button_new_with_label("New PIN");
    gtk_widget_add_css_class(regen_btn, "action-btn");
    g_signal_connect(regen_btn, "clicked", G_CALLBACK(on_regen_pin_clicked), st);

    gtk_box_append(GTK_BOX(pin_mid), keycaps_box);
    gtk_box_append(GTK_BOX(pin_mid), pin_spacer);
    gtk_box_append(GTK_BOX(pin_mid), copy_btn);
    gtk_box_append(GTK_BOX(pin_mid), regen_btn);
    gtk_box_append(GTK_BOX(pin_card), pin_mid);

    gtk_box_append(GTK_BOX(pin_card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    GtkWidget* pin_foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    st->ip_label = gtk_label_new(ip_str.c_str());
    gtk_widget_add_css_class(st->ip_label, "mono-info");
    gtk_widget_set_halign(st->ip_label, GTK_ALIGN_START);
    gtk_widget_set_hexpand(st->ip_label, TRUE);

    st->trusted_label = gtk_label_new("0 paired devices");
    gtk_widget_add_css_class(st->trusted_label, "subtitle");
    GtkWidget* rev_btn = gtk_button_new_with_label("Revoke");
    gtk_widget_add_css_class(rev_btn, "action-btn");
    g_signal_connect(rev_btn, "clicked", G_CALLBACK(on_revoke_paired_clicked), st);

    gtk_box_append(GTK_BOX(pin_foot), st->ip_label);
    gtk_box_append(GTK_BOX(pin_foot), st->trusted_label);
    gtk_box_append(GTK_BOX(pin_foot), rev_btn);
    gtk_box_append(GTK_BOX(pin_card), pin_foot);
    gtk_box_append(GTK_BOX(host_page), pin_card);

    // Unified Connected Client + 4-Metric Sparklines Card
    GtkWidget* client_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 11);
    gtk_widget_add_css_class(client_card, "card-surface");

    GtkWidget* cc_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* cc_left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(cc_left, TRUE);
    GtkWidget* cc_title = gtk_label_new("Connected Client");
    gtk_widget_add_css_class(cc_title, "card-title");
    gtk_widget_set_halign(cc_title, GTK_ALIGN_START);
    st->conn_client_sub = gtk_label_new("Waiting for incoming connection...");
    gtk_widget_add_css_class(st->conn_client_sub, "mono-info");
    gtk_widget_set_halign(st->conn_client_sub, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(cc_left), cc_title);
    gtk_box_append(GTK_BOX(cc_left), st->conn_client_sub);

    st->disconnect_btn = gtk_button_new_with_label("Disconnect");
    gtk_widget_add_css_class(st->disconnect_btn, "action-btn");
    gtk_widget_set_valign(st->disconnect_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_sensitive(st->disconnect_btn, FALSE);
    g_signal_connect(st->disconnect_btn, "clicked", G_CALLBACK(on_disconnect_client_clicked), st);

    gtk_box_append(GTK_BOX(cc_top), cc_left);
    gtk_box_append(GTK_BOX(cc_top), st->disconnect_btn);
    gtk_box_append(GTK_BOX(client_card), cc_top);
    gtk_box_append(GTK_BOX(client_card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    GtkWidget* tel_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(tel_row), TRUE);
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("DISPLAY", "Standby", &st->disp_hist, &st->metric_res_val, &st->spark_disp));
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("FRAME RATE", "—", nullptr, &st->metric_fps_val, nullptr));
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("ENCODE", "—", &st->enc_hist, &st->metric_enc_val, &st->spark_enc));
    gtk_box_append(GTK_BOX(tel_row),
                   make_telemetry_col("BITRATE", "—", &st->bw_hist, &st->metric_bw_val, &st->spark_bw));
    gtk_box_append(GTK_BOX(client_card), tel_row);
    gtk_box_append(GTK_BOX(host_page), client_card);

    // Bottom 2-Column Configuration Cards (DISPLAY | STREAM)
    GtkWidget* cfg_grid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(cfg_grid), TRUE);

    GtkWidget* disp_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(disp_card, "card-surface");
    GtkWidget* dk = gtk_label_new("DISPLAY");
    gtk_widget_add_css_class(dk, "section-k");
    gtk_widget_set_halign(dk, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(disp_card), dk);

    const char* vdisp_modes[] = {"Virtual Solo", "Virtual Extend", "Physical Only", nullptr};
    st->host_vdisp_mode_dd = gtk_drop_down_new_from_strings(vdisp_modes);
    gtk_box_append(GTK_BOX(disp_card), make_labeled_row("Mode", st->host_vdisp_mode_dd));

    const char* host_res_opts[] = {
        "Follow Client (Auto)",
        "1280 × 800 (16:10)",
        "1440 × 900 (16:10)",
        "1600 × 1000 (16:10)",
        "1680 × 1050 (16:10)",
        "1920 × 1080 (Full HD)",
        "1920 × 1200 (WUXGA)",
        "2048 × 1280 (HiDPI 16:10)",
        "2560 × 1440 (QHD)",
        "2560 × 1600 (WQXGA)",
        "2880 × 1800 (Retina 16:10)",
        "3440 × 1440 (Ultrawide)",
        "3840 × 2160 (4K UHD)",
        "Custom (W × H)",
        nullptr
    };
    st->host_res_dd = gtk_drop_down_new_from_strings(host_res_opts);
    g_signal_connect(st->host_res_dd, "notify::selected", G_CALLBACK(on_host_res_changed), st);
    gtk_box_append(GTK_BOX(disp_card), make_labeled_row("Resolution", st->host_res_dd));

    st->host_custom_res_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    st->host_custom_w_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->host_custom_w_entry), "1920");
    gtk_widget_set_size_request(st->host_custom_w_entry, 66, -1);
    st->host_custom_h_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->host_custom_h_entry), "1200");
    gtk_widget_set_size_request(st->host_custom_h_entry, 66, -1);
    GtkWidget* x_lbl = gtk_label_new("×");
    gtk_widget_add_css_class(x_lbl, "field-lbl");
    GtkWidget* apply_res_btn = gtk_button_new_with_label("Apply");
    gtk_widget_add_css_class(apply_res_btn, "primary-btn");
    g_signal_connect(apply_res_btn, "clicked", G_CALLBACK(on_host_custom_apply_clicked), st);
    GtkWidget* cr_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(cr_spacer, TRUE);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), cr_spacer);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), st->host_custom_w_entry);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), x_lbl);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), st->host_custom_h_entry);
    gtk_box_append(GTK_BOX(st->host_custom_res_box), apply_res_btn);
    gtk_widget_set_visible(st->host_custom_res_box, FALSE);
    gtk_box_append(GTK_BOX(disp_card), st->host_custom_res_box);

    std::vector<std::string> disp_names;
    std::vector<const char*> disp_ptrs;
    for (const auto& d : st->displays) {
        disp_names.push_back(d.name + " (" + std::to_string(d.width) + "x" + std::to_string(d.height) + ")");
    }
    if (disp_names.empty()) disp_names.push_back("Primary Display");
    for (const auto& s : disp_names) disp_ptrs.push_back(s.c_str());
    disp_ptrs.push_back(nullptr);
    st->host_disp_dd = gtk_drop_down_new_from_strings(disp_ptrs.data());
    gtk_box_append(GTK_BOX(disp_card), make_labeled_row("Monitor", st->host_disp_dd));

    GtkWidget* stream_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(stream_card, "card-surface");
    GtkWidget* sk = gtk_label_new("STREAM");
    gtk_widget_add_css_class(sk, "section-k");
    gtk_widget_set_halign(sk, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(stream_card), sk);

    const char* host_codecs[] = {"H.264 VAAPI", "HEVC VAAPI", "H.264 x264", nullptr};
    st->host_codec_dd = gtk_drop_down_new_from_strings(host_codecs);
    gtk_box_append(GTK_BOX(stream_card), make_labeled_row("Encoder", st->host_codec_dd));

    const char* fps_opts[] = {"30 FPS", "60 FPS", "75 FPS", "120 FPS", nullptr};
    st->host_fps_dd = gtk_drop_down_new_from_strings(fps_opts);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(st->host_fps_dd), 1);
    gtk_box_append(GTK_BOX(stream_card), make_labeled_row("Target FPS", st->host_fps_dd));

    st->host_bitrate_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 5, 60, 5);
    gtk_range_set_value(GTK_RANGE(st->host_bitrate_scale), 15);
    gtk_widget_set_size_request(st->host_bitrate_scale, 130, -1);
    gtk_scale_set_draw_value(GTK_SCALE(st->host_bitrate_scale), FALSE);
    g_signal_connect(st->host_bitrate_scale, "value-changed", G_CALLBACK(on_host_bitrate_changed), st);
    gtk_box_append(GTK_BOX(stream_card),
                   make_labeled_row("Bitrate (15 Mbps)", st->host_bitrate_scale, &st->host_bitrate_label));

    st->host_audio_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_audio_switch, "audio-switch");
    gtk_switch_set_active(GTK_SWITCH(st->host_audio_switch), TRUE);
    gtk_box_append(GTK_BOX(stream_card), make_labeled_row("System Audio", st->host_audio_switch));

    gtk_box_append(GTK_BOX(cfg_grid), disp_card);
    gtk_box_append(GTK_BOX(cfg_grid), stream_card);
    gtk_box_append(GTK_BOX(host_page), cfg_grid);
    gtk_stack_add_named(GTK_STACK(st->stack), host_page, "host");

    // ---------- DEVICES PAGE ----------
    GtkWidget* dev_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(dev_page, 18);
    gtk_widget_set_margin_bottom(dev_page, 16);
    gtk_widget_set_margin_start(dev_page, 22);
    gtk_widget_set_margin_end(dev_page, 22);

    GtkWidget* cp_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* cp_title = gtk_label_new("Devices & Quick Connect");
    gtk_widget_add_css_class(cp_title, "page-title");
    gtk_widget_set_hexpand(cp_title, TRUE);
    gtk_widget_set_halign(cp_title, GTK_ALIGN_START);
    GtkWidget* ref_btn = gtk_button_new_with_label("Scan LAN");
    gtk_widget_add_css_class(ref_btn, "action-btn");
    g_signal_connect(ref_btn, "clicked", G_CALLBACK(on_refresh_disc_clicked), st);
    gtk_box_append(GTK_BOX(cp_hdr), cp_title);
    gtk_box_append(GTK_BOX(cp_hdr), ref_btn);
    gtk_box_append(GTK_BOX(dev_page), cp_hdr);

    GtkWidget* disc_scroll = gtk_scrolled_window_new();
    gtk_widget_set_size_request(disc_scroll, -1, 150);
    st->disc_list = gtk_list_box_new();
    g_signal_connect(st->disc_list, "row-activated", G_CALLBACK(on_disc_row_activated), st);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(disc_scroll), st->disc_list);
    gtk_box_append(GTK_BOX(dev_page), disc_scroll);

    GtkWidget* ccard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(ccard, "card-surface");
    GtkWidget* ccols = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_set_homogeneous(GTK_BOX(ccols), TRUE);

    GtkWidget* cleft = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    st->client_ip_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->client_ip_entry), "192.168.1.x");
    gtk_box_append(GTK_BOX(cleft), make_labeled_row("Host IP", st->client_ip_entry));

    st->client_port_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->client_port_entry), "47989");
    gtk_box_append(GTK_BOX(cleft), make_labeled_row("Port", st->client_port_entry));

    st->client_pin_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(st->client_pin_entry), "6-digit PIN");
    gtk_box_append(GTK_BOX(cleft), make_labeled_row("Access PIN", st->client_pin_entry));

    GtkWidget* cright = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    const char* cli_codecs[] = {"H.264", "HEVC (H.265)", nullptr};
    st->client_codec_dd = gtk_drop_down_new_from_strings(cli_codecs);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Codec", st->client_codec_dd));

    st->client_fps_dd = gtk_drop_down_new_from_strings(fps_opts);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(st->client_fps_dd), 1);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Target FPS", st->client_fps_dd));

    st->client_bitrate_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 5, 60, 5);
    gtk_range_set_value(GTK_RANGE(st->client_bitrate_scale), 15);
    gtk_widget_set_size_request(st->client_bitrate_scale, 130, -1);
    gtk_scale_set_draw_value(GTK_SCALE(st->client_bitrate_scale), TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(st->client_bitrate_scale), GTK_POS_RIGHT);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Bitrate (Mbps)", st->client_bitrate_scale));

    st->client_audio_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->client_audio_switch, "audio-switch");
    gtk_switch_set_active(GTK_SWITCH(st->client_audio_switch), TRUE);
    gtk_box_append(GTK_BOX(cright), make_labeled_row("Receive Audio", st->client_audio_switch));

    gtk_box_append(GTK_BOX(ccols), cleft);
    gtk_box_append(GTK_BOX(ccols), cright);
    gtk_box_append(GTK_BOX(ccard), ccols);

    GtkWidget* cfoot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    st->client_status_label = gtk_label_new("Select a LAN host or enter IP + PIN.");
    gtk_widget_add_css_class(st->client_status_label, "subtitle");
    gtk_widget_set_halign(st->client_status_label, GTK_ALIGN_START);
    gtk_widget_set_hexpand(st->client_status_label, TRUE);
    GtkWidget* conn_btn = gtk_button_new_with_label("Connect (SDL3)");
    gtk_widget_add_css_class(conn_btn, "primary-btn");
    g_signal_connect(conn_btn, "clicked", G_CALLBACK(on_connect_clicked), st);
    gtk_box_append(GTK_BOX(cfoot), st->client_status_label);
    gtk_box_append(GTK_BOX(cfoot), conn_btn);
    gtk_box_append(GTK_BOX(ccard), cfoot);

    gtk_box_append(GTK_BOX(dev_page), ccard);
    gtk_stack_add_named(GTK_STACK(st->stack), dev_page, "devices");

    // ---------- SETTINGS PAGE ----------
    GtkWidget* set_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(set_page, 18);
    gtk_widget_set_margin_bottom(set_page, 16);
    gtk_widget_set_margin_start(set_page, 22);
    gtk_widget_set_margin_end(set_page, 22);

    GtkWidget* sp_title = gtk_label_new("Host Settings");
    gtk_widget_add_css_class(sp_title, "page-title");
    gtk_widget_set_halign(sp_title, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(set_page), sp_title);

    GtkWidget* scard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(scard, "card-surface");
    GtkWidget* sk_hdr = gtk_label_new("SERVICE & ENVIRONMENT");
    gtk_widget_add_css_class(sk_hdr, "section-k");
    gtk_widget_set_halign(sk_hdr, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(scard), sk_hdr);

    st->host_switch = gtk_switch_new();
    gtk_widget_add_css_class(st->host_switch, "audio-switch");
    g_signal_connect(st->host_switch, "state-set", G_CALLBACK(on_host_switch_state), st);
    gtk_box_append(GTK_BOX(scard), make_labeled_row("Enable Linux Host Server", st->host_switch));

    st->settings_vdisp_label = gtk_label_new("Checking VKMS...");
    gtk_widget_add_css_class(st->settings_vdisp_label, "mono-info");
    gtk_box_append(GTK_BOX(scard), make_labeled_row("Virtual Display Backend", st->settings_vdisp_label));

    GtkWidget* dl_btn = gtk_button_new_with_label("Open ~/Downloads/RaguDesk");
    gtk_widget_add_css_class(dl_btn, "action-btn");
    g_signal_connect(dl_btn, "clicked", G_CALLBACK(on_open_downloads_clicked), st);
    gtk_box_append(GTK_BOX(scard), make_labeled_row("Incoming Files Directory", dl_btn));

    GtkWidget* trust_ctrl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    st->settings_trusted_label = gtk_label_new("0 paired devices");
    gtk_widget_add_css_class(st->settings_trusted_label, "mono-info");
    GtkWidget* s_rev = gtk_button_new_with_label("Revoke All");
    gtk_widget_add_css_class(s_rev, "action-btn");
    g_signal_connect(s_rev, "clicked", G_CALLBACK(on_revoke_paired_clicked), st);
    gtk_box_append(GTK_BOX(trust_ctrl), st->settings_trusted_label);
    gtk_box_append(GTK_BOX(trust_ctrl), s_rev);
    gtk_box_append(GTK_BOX(scard), make_labeled_row("Trusted Client Pairing", trust_ctrl));

    gtk_box_append(GTK_BOX(set_page), scard);
    gtk_stack_add_named(GTK_STACK(st->stack), set_page, "settings");
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "host");

    // ================= 3. RIGHT FILE TRANSFERS DRAWER (288px) =================
    st->file_drawer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(st->file_drawer, "drawer");
    gtk_widget_set_size_request(st->file_drawer, 288, -1);

    GtkWidget* fd_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* fd_titles = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(fd_titles, TRUE);
    GtkWidget* fd_title = gtk_label_new("File Transfers");
    gtk_widget_add_css_class(fd_title, "drawer-title");
    gtk_widget_set_halign(fd_title, GTK_ALIGN_START);
    GtkWidget* fd_sub = gtk_label_new("Historial y progreso");
    gtk_widget_add_css_class(fd_sub, "subtitle");
    gtk_widget_set_halign(fd_sub, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(fd_titles), fd_title);
    gtk_box_append(GTK_BOX(fd_titles), fd_sub);

    GtkWidget* fd_folder = gtk_button_new_from_icon_name("folder-open-symbolic");
    gtk_widget_add_css_class(fd_folder, "icon-btn");
    gtk_widget_set_tooltip_text(fd_folder, "Open Downloads Folder");
    g_signal_connect(fd_folder, "clicked", G_CALLBACK(on_open_downloads_clicked), st);

    GtkWidget* fd_close = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(fd_close, "icon-btn");
    gtk_widget_set_tooltip_text(fd_close, "Hide File Transfers");
    g_signal_connect(fd_close, "clicked", G_CALLBACK(on_close_drawer_clicked), st);

    gtk_box_append(GTK_BOX(fd_hdr), fd_titles);
    gtk_box_append(GTK_BOX(fd_hdr), fd_folder);
    gtk_box_append(GTK_BOX(fd_hdr), fd_close);
    gtk_box_append(GTK_BOX(st->file_drawer), fd_hdr);

    GtkWidget* tr_scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(tr_scroll, TRUE);
    st->transfers_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tr_scroll), st->transfers_box);
    gtk_box_append(GTK_BOX(st->file_drawer), tr_scroll);

    st->drawer_hint_label = gtk_label_new("E2EE SHA-256 verified transfers");
    gtk_widget_add_css_class(st->drawer_hint_label, "subtitle");
    gtk_widget_set_halign(st->drawer_hint_label, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(st->file_drawer), st->drawer_hint_label);

    st->drop_btn = gtk_button_new_with_label("Drag & Drop files to send...");
    gtk_widget_add_css_class(st->drop_btn, "drop-zone");
    g_signal_connect(st->drop_btn, "clicked", G_CALLBACK(on_drop_zone_clicked), st);

    GtkDropTarget* drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    g_signal_connect(drop, "drop", G_CALLBACK(on_files_dropped), st);
    g_signal_connect(drop, "enter", G_CALLBACK(on_drop_enter), st);
    g_signal_connect(drop, "leave", G_CALLBACK(on_drop_leave), st);
    gtk_widget_add_controller(st->drop_btn, GTK_EVENT_CONTROLLER(drop));
    gtk_box_append(GTK_BOX(st->file_drawer), st->drop_btn);

    gtk_box_append(GTK_BOX(shell), sidebar);
    gtk_box_append(GTK_BOX(shell), st->stack);
    gtk_box_append(GTK_BOX(shell), st->file_drawer);
    gtk_window_set_child(GTK_WINDOW(win), shell);

    seed_recent_downloads(st);
    gtk_switch_set_active(GTK_SWITCH(st->host_switch), TRUE);
    st->scanner.start([st](const std::vector<novadesk::DiscoveredHost>& list) {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        st->discovered = list;
        st->disc_dirty = true;
    });

    g_timeout_add(450, on_ui_tick, st);
    on_ui_tick(st);
    gtk_window_present(GTK_WINDOW(win));
}

gboolean on_unix_quit(gpointer user_data) {
    perform_real_quit(static_cast<AppState*>(user_data));
    return G_SOURCE_REMOVE;
}

} // namespace

int main(int argc, char** argv) {
    AppState state;
    state.exe_dir = get_self_dir();
    {
        auto probe = novadesk::create_linux_host_backend(true);
        if (probe.capture) {
            state.displays = probe.capture->list_displays();
        }
    }
    GtkApplication* app = gtk_application_new("com.ragudesk.app", G_APPLICATION_DEFAULT_FLAGS);
    state.app = app;
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), &state);
    g_unix_signal_add(SIGINT, on_unix_quit, &state);
    g_unix_signal_add(SIGTERM, on_unix_quit, &state);
    int rc = g_application_run(G_APPLICATION(app), argc, argv);
    if (state.quit_confirm_timer) {
        g_source_remove(state.quit_confirm_timer);
        state.quit_confirm_timer = 0;
    }
    state.scanner.stop();
    if (state.host) state.host->stop();
    g_object_unref(app);
    return rc;
}
