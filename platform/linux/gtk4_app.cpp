#include "../../core/discovery.hpp"
#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "ffmpeg_encoder.hpp"
#include "pulse_audio.hpp"
#include "x11_capture.hpp"
#include "x11_input.hpp"

#include <gtk/gtk.h>
#include <glib-unix.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

static const char* kObsidianCss = R"CSS(
window {
    background-color: #0B0D11;
    color: #F3F4F6;
    font-family: "Inter", "Noto Sans", sans-serif;
    font-size: 13px;
}
.sidebar {
    background-color: #0E1117;
    border-right: 1px solid rgba(255, 255, 255, 0.09);
    padding: 16px 12px;
}
.brand-badge {
    background-color: #EF4444;
    color: #FFFFFF;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 12px;
    font-weight: 800;
    border-radius: 7px;
    min-width: 28px;
    min-height: 28px;
}
.brand-name {
    font-size: 15px;
    font-weight: 700;
    color: #F3F4F6;
    letter-spacing: -0.2px;
}
.brand-ver {
    background-color: #1B202A;
    color: #9CA3AF;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 5px;
    padding: 1px 6px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
    font-weight: 600;
}
.brand-sub {
    color: #6B7280;
    font-size: 11px;
    font-weight: 500;
}
.footer-cap {
    color: #6B7280;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 10px;
}
.page-title {
    font-size: 18px;
    font-weight: 700;
    color: #F3F4F6;
    letter-spacing: -0.2px;
}
.section-k {
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 0.9px;
    color: #6B7280;
}
.field-lbl {
    font-size: 12px;
    font-weight: 500;
    color: #9CA3AF;
}
.subtitle {
    color: #9CA3AF;
    font-size: 11px;
}
.mono-info {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 11px;
    color: #9CA3AF;
}
.surface {
    background-color: #13161D;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 10px;
    padding: 12px 14px;
}
.metric-tile {
    background-color: #1B202A;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 8px;
    padding: 9px 11px;
}
.metric-v {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 14px;
    font-weight: 700;
    color: #F3F4F6;
}
.pin-plate {
    background-color: #0E1117;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 8px 12px;
}
.pin-digits {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-feature-settings: "tnum" 1;
    font-size: 24px;
    font-weight: 700;
    letter-spacing: 6px;
    color: #F3F4F6;
}
.pill-live {
    background-color: rgba(34, 197, 94, 0.14);
    border: 1px solid rgba(34, 197, 94, 0.32);
    color: #22C55E;
    border-radius: 999px;
    padding: 3px 10px;
    font-size: 11px;
    font-weight: 600;
}
.pill-idle {
    background-color: #1B202A;
    border: 1px solid rgba(255, 255, 255, 0.09);
    color: #9CA3AF;
    border-radius: 999px;
    padding: 3px 10px;
    font-size: 11px;
    font-weight: 600;
}
button.nav-btn {
    background-color: transparent;
    background-image: none;
    color: #9CA3AF;
    font-size: 13px;
    font-weight: 600;
    border-radius: 8px;
    padding: 8px 12px;
    border: none;
    border-left: 3px solid transparent;
    box-shadow: none;
}
button.nav-btn:hover {
    background-color: #1B202A;
    color: #F3F4F6;
}
button.nav-btn.nav-active {
    background-color: #1B202A;
    color: #F3F4F6;
    border-left: 3px solid #EF4444;
}
button.primary-btn {
    background-color: #EF4444;
    background-image: none;
    color: #FFFFFF;
    font-size: 12px;
    font-weight: 600;
    border-radius: 8px;
    padding: 6px 14px;
    border: none;
    box-shadow: none;
}
button.primary-btn:hover {
    background-color: #F87171;
}
button.secondary-btn {
    background-color: #1B202A;
    background-image: none;
    color: #F3F4F6;
    font-size: 12px;
    font-weight: 500;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 5px 11px;
    box-shadow: none;
}
button.secondary-btn:hover {
    background-color: #232936;
    border-color: rgba(255, 255, 255, 0.16);
}
button.quit-btn {
    background-color: rgba(239, 68, 68, 0.10);
    background-image: none;
    color: #F87171;
    font-size: 11px;
    font-weight: 600;
    border: 1px solid rgba(239, 68, 68, 0.28);
    border-radius: 8px;
    padding: 6px 10px;
    box-shadow: none;
}
button.quit-btn:hover {
    background-color: #EF4444;
    border-color: #EF4444;
    color: #FFFFFF;
}
.quit-confirm {
    background-color: rgba(239, 68, 68, 0.10);
    border: 1px solid rgba(239, 68, 68, 0.35);
    border-radius: 8px;
    padding: 8px 9px;
}
.quit-warn {
    color: #FCA5A5;
    font-size: 11px;
    font-weight: 600;
}
dropdown > button {
    background-color: #0E1117;
    background-image: none;
    color: #F3F4F6;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 10px;
    min-height: 28px;
    font-size: 12px;
    box-shadow: none;
}
dropdown > button:hover {
    background-color: #1B202A;
    border-color: rgba(255, 255, 255, 0.18);
}
popover > contents {
    background-color: #13161D;
    color: #F3F4F6;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 9px;
}
popover listview row:selected {
    background-color: #1B202A;
    color: #F3F4F6;
}
entry {
    background-color: #0E1117;
    color: #F3F4F6;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 8px;
    padding: 4px 9px;
    min-height: 28px;
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 12px;
}
entry:focus-within {
    border-color: #EF4444;
}
switch {
    background-color: #1B202A;
    border: 1px solid rgba(255, 255, 255, 0.12);
    border-radius: 999px;
    min-width: 40px;
    min-height: 22px;
}
switch:checked {
    background-color: #EF4444;
    border-color: #EF4444;
}
switch > slider {
    background-color: #F3F4F6;
    border-radius: 999px;
    min-width: 16px;
    min-height: 16px;
    margin: 2px;
}
scale trough {
    background-color: #0E1117;
    border: 1px solid rgba(255, 255, 255, 0.08);
    border-radius: 999px;
    min-height: 5px;
}
scale highlight {
    background-color: #EF4444;
    border-radius: 999px;
}
scale slider {
    background-color: #F3F4F6;
    border: 1px solid #0B0D11;
    border-radius: 999px;
    min-width: 14px;
    min-height: 14px;
    margin: -5px 0;
}
scale value {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
    font-size: 11px;
    color: #9CA3AF;
}
list {
    background-color: #0E1117;
    border: 1px solid rgba(255, 255, 255, 0.10);
    border-radius: 9px;
}
list > row {
    padding: 9px 12px;
    border-bottom: 1px solid rgba(255, 255, 255, 0.06);
    color: #F3F4F6;
}
list > row:hover {
    background-color: #1B202A;
}
list > row:selected {
    background-color: #232936;
    color: #F3F4F6;
}
separator {
    background-color: rgba(255, 255, 255, 0.08);
}
)CSS";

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

    GtkWidget* stack = nullptr;
    GtkWidget* nav_host_btn = nullptr;
    GtkWidget* nav_conn_btn = nullptr;
    GtkWidget* quit_btn = nullptr;
    GtkWidget* quit_confirm_box = nullptr;

    // Host widgets
    GtkWidget* host_switch = nullptr;
    GtkWidget* pin_label = nullptr;
    GtkWidget* ip_label = nullptr;
    GtkWidget* host_status_label = nullptr;
    GtkWidget* host_stats_label = nullptr;
    GtkWidget* trusted_label = nullptr;
    GtkWidget* host_disp_dd = nullptr;
    GtkWidget* host_vdisp_mode_dd = nullptr;
    GtkWidget* host_res_dd = nullptr;
    GtkWidget* host_custom_res_box = nullptr;
    GtkWidget* host_custom_w_entry = nullptr;
    GtkWidget* host_custom_h_entry = nullptr;
    GtkWidget* vdisp_status_label = nullptr;
    GtkWidget* host_codec_dd = nullptr;
    GtkWidget* host_fps_dd = nullptr;
    GtkWidget* host_bitrate_scale = nullptr;
    GtkWidget* host_audio_switch = nullptr;

    // Host live metric tiles
    GtkWidget* metric_res_val = nullptr;
    GtkWidget* metric_fps_val = nullptr;
    GtkWidget* metric_enc_val = nullptr;
    GtkWidget* metric_bw_val = nullptr;

    // Client widgets
    GtkWidget* disc_list = nullptr;
    GtkWidget* client_ip_entry = nullptr;
    GtkWidget* client_port_entry = nullptr;
    GtkWidget* client_pin_entry = nullptr;
    GtkWidget* client_codec_dd = nullptr;
    GtkWidget* client_fps_dd = nullptr;
    GtkWidget* client_bitrate_scale = nullptr;
    GtkWidget* client_audio_switch = nullptr;
    GtkWidget* client_status_label = nullptr;
};

std::string get_self_dir() {
    char buf[4096]{};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        return std::filesystem::path(std::string(buf, static_cast<size_t>(n))).parent_path().string();
    }
    return ".";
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
        set_status_pill(st->host_status_label, "Offline", false);
        gtk_label_set_text(GTK_LABEL(st->host_stats_label), "Host stopped.");
        if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), "Offline");
        if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), "—");
        if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), "—");
        if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), "—");
        return;
    }

    auto cap = std::make_unique<novadesk::X11ScreenCapture>();
    auto enc = std::make_unique<novadesk::FFmpegVideoEncoder>();
    auto inp = std::make_unique<novadesk::X11InputInjector>();
    auto aud = std::make_unique<novadesk::PulseAudioCapture>();
    auto clip = std::make_unique<novadesk::X11Clipboard>();

    st->host = std::make_unique<novadesk::HostEngine>(
        std::move(cap), std::move(enc), std::move(inp), std::move(aud), std::move(clip));

    novadesk::HostOptions opts;
    opts.os_name = "linux";
    opts.pin = gtk_label_get_text(GTK_LABEL(st->pin_label));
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
        std::string ip_str = (ips.empty() ? std::string("127.0.0.1") : ips[0]) +
                             ":" + std::to_string(opts.tcp_port) +
                             "  ·  ~/Downloads/RaguDesk";
        gtk_label_set_text(GTK_LABEL(st->ip_label), ip_str.c_str());

        std::string pill = "Online  ·  :" + std::to_string(opts.tcp_port);
        set_status_pill(st->host_status_label, pill.c_str(), true);
    } else {
        st->host.reset();
        gtk_switch_set_active(GTK_SWITCH(st->host_switch), FALSE);
        set_status_pill(st->host_status_label, "Port Busy", false);
    }
}

gboolean on_host_switch_state(GtkSwitch*, gboolean state, gpointer user_data) {
    start_or_stop_host(static_cast<AppState*>(user_data), state != FALSE);
    return FALSE;
}

void on_regen_pin_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    std::string np = novadesk::generate_random_pin();
    novadesk::save_host_pin(np);
    gtk_label_set_text(GTK_LABEL(st->pin_label), np.c_str());
    if (st->host) st->host->set_pin(np);
}

void on_revoke_paired_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host) st->host->revoke_trusted_clients();
    else novadesk::clear_trusted_clients();
    if (st->trusted_label) {
        gtk_label_set_text(GTK_LABEL(st->trusted_label), "0 paired devices");
    }
}

void on_copy_pin_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GdkClipboard* cb = gdk_display_get_clipboard(gdk_display_get_default());
    gdk_clipboard_set_text(cb, gtk_label_get_text(GTK_LABEL(st->pin_label)));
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

void set_active_nav(AppState* st, bool is_host) {
    if (st->nav_host_btn) {
        if (is_host) gtk_widget_add_css_class(st->nav_host_btn, "nav-active");
        else gtk_widget_remove_css_class(st->nav_host_btn, "nav-active");
    }
    if (st->nav_conn_btn) {
        if (!is_host) gtk_widget_add_css_class(st->nav_conn_btn, "nav-active");
        else gtk_widget_remove_css_class(st->nav_conn_btn, "nav-active");
    }
}

void on_nav_host(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "host");
    set_active_nav(st, true);
}

void on_nav_connect(GtkButton*, gpointer ud) {
    auto* st = static_cast<AppState*>(ud);
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), "connect");
    set_active_nav(st, false);
}

gboolean on_ui_tick(gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->host && st->host->is_running()) {
        auto hs = st->host->stats();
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

            std::snprintf(buf, sizeof(buf), "%.1f ms", hs.encode_us / 1000.0);
            if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), buf);

            std::snprintf(buf, sizeof(buf), "%.1f Mbps", hs.bitrate_kbps / 1000.0);
            if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), buf);

            std::string sess = "Client: " + hs.client_addr +
                               (hs.encoder_name.empty() ? "" : ("  ·  " + hs.encoder_name));
            gtk_label_set_text(GTK_LABEL(st->host_stats_label), sess.c_str());

            if (st->vdisp_status_label) {
                guint vidx = st->host_vdisp_mode_dd
                                 ? gtk_drop_down_get_selected(GTK_DROP_DOWN(st->host_vdisp_mode_dd))
                                 : 0;
                const char* mode_str = (vidx == 2) ? "Physical Output" : (vidx == 1 ? "Virtual Extend" : "Virtual Solo");
                gtk_label_set_text(GTK_LABEL(st->vdisp_status_label), mode_str);
            }
        } else {
            if (st->metric_res_val) gtk_label_set_text(GTK_LABEL(st->metric_res_val), "Standby");
            if (st->metric_fps_val) gtk_label_set_text(GTK_LABEL(st->metric_fps_val), "—");
            if (st->metric_enc_val) gtk_label_set_text(GTK_LABEL(st->metric_enc_val), "—");
            if (st->metric_bw_val) gtk_label_set_text(GTK_LABEL(st->metric_bw_val), "—");

            gtk_label_set_text(GTK_LABEL(st->host_stats_label),
                               "Waiting for incoming connection...");
            if (st->vdisp_status_label) {
                bool vkms_loaded = std::filesystem::exists("/sys/module/vkms");
                gtk_label_set_text(GTK_LABEL(st->vdisp_status_label),
                                   vkms_loaded ? "VKMS Virtual Ready" : "Virtual Helper Ready");
            }
        }
    }
    if (st->trusted_label) {
        auto tc = novadesk::list_trusted_clients();
        std::string tstr = std::to_string(tc.size()) +
                           (tc.size() == 1 ? " paired device" : " paired devices");
        gtk_label_set_text(GTK_LABEL(st->trusted_label), tstr.c_str());
    }

    std::vector<novadesk::DiscoveredHost> hosts_copy;
    bool dirty = false;
    {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        if (st->disc_dirty) {
            hosts_copy = st->discovered;
            st->disc_dirty = false;
            dirty = true;
        }
    }
    if (dirty && st->disc_list) {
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
    return G_SOURCE_CONTINUE;
}

GtkWidget* make_labeled_row(const char* label_txt, GtkWidget* control) {
    GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* lbl = gtk_label_new(label_txt);
    gtk_widget_add_css_class(lbl, "field-lbl");
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_box_append(GTK_BOX(hbox), lbl);
    gtk_box_append(GTK_BOX(hbox), control);
    return hbox;
}

GtkWidget* make_metric_tile(const char* title, const char* init_val, GtkWidget** out_val_lbl) {
    GtkWidget* tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_add_css_class(tile, "metric-tile");

    GtkWidget* k = gtk_label_new(title);
    gtk_widget_add_css_class(k, "section-k");
    gtk_widget_set_halign(k, GTK_ALIGN_START);

    GtkWidget* v = gtk_label_new(init_val);
    gtk_widget_add_css_class(v, "metric-v");
    gtk_widget_set_halign(v, GTK_ALIGN_START);

    gtk_box_append(GTK_BOX(tile), k);
    gtk_box_append(GTK_BOX(tile), v);
    if (out_val_lbl) *out_val_lbl = v;
    return tile;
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
    if (st->app) {
        g_application_quit(G_APPLICATION(st->app));
    }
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
    gtk_css_provider_load_from_string(css, kObsidianCss);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget* win = gtk_application_window_new(app);
    st->main_window = GTK_WINDOW(win);
    gtk_window_set_title(GTK_WINDOW(win), "RaguDesk 1.2");
    gtk_window_set_default_size(GTK_WINDOW(win), 880, 560);
    g_signal_connect(win, "close-request", G_CALLBACK(on_window_close_request), st);
    g_signal_connect(win, "destroy", G_CALLBACK(on_window_destroy), st);

    GtkWidget* shell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    // ================= SIDEBAR =================
    GtkWidget* sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(sidebar, "sidebar");
    gtk_widget_set_size_request(sidebar, 196, -1);

    GtkWidget* brand_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* badge = gtk_label_new("RD");
    gtk_widget_add_css_class(badge, "brand-badge");
    gtk_label_set_xalign(GTK_LABEL(badge), 0.5f);
    GtkWidget* brand_nm = gtk_label_new("RaguDesk");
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

    st->nav_host_btn = gtk_button_new_with_label("Host");
    gtk_widget_add_css_class(st->nav_host_btn, "nav-btn");
    gtk_widget_add_css_class(st->nav_host_btn, "nav-active");
    gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(st->nav_host_btn))), 0.0f);
    g_signal_connect(st->nav_host_btn, "clicked", G_CALLBACK(on_nav_host), st);

    st->nav_conn_btn = gtk_button_new_with_label("Connect");
    gtk_widget_add_css_class(st->nav_conn_btn, "nav-btn");
    gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(st->nav_conn_btn))), 0.0f);
    g_signal_connect(st->nav_conn_btn, "clicked", G_CALLBACK(on_nav_connect), st);

    GtkWidget* nav_spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(nav_spacer, TRUE);

    st->quit_btn = gtk_button_new_with_label("Cerrar servidor y salir");
    gtk_widget_add_css_class(st->quit_btn, "quit-btn");
    g_signal_connect(st->quit_btn, "clicked", G_CALLBACK(on_quit_btn_clicked), st);

    st->quit_confirm_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(st->quit_confirm_box, "quit-confirm");
    GtkWidget* warn_lbl = gtk_label_new("Sesión remota activa.\n¿Cerrar servidor?");
    gtk_widget_add_css_class(warn_lbl, "quit-warn");
    gtk_widget_set_halign(warn_lbl, GTK_ALIGN_START);
    gtk_label_set_wrap(GTK_LABEL(warn_lbl), TRUE);
    GtkWidget* qc_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(qc_btns), TRUE);
    GtkWidget* qc_yes = gtk_button_new_with_label("Salir");
    gtk_widget_add_css_class(qc_yes, "primary-btn");
    g_signal_connect(qc_yes, "clicked", G_CALLBACK(on_quit_confirm_yes), st);
    GtkWidget* qc_no = gtk_button_new_with_label("Cancelar");
    gtk_widget_add_css_class(qc_no, "secondary-btn");
    g_signal_connect(qc_no, "clicked", G_CALLBACK(on_quit_confirm_cancel), st);
    gtk_box_append(GTK_BOX(qc_btns), qc_yes);
    gtk_box_append(GTK_BOX(qc_btns), qc_no);
    gtk_box_append(GTK_BOX(st->quit_confirm_box), warn_lbl);
    gtk_box_append(GTK_BOX(st->quit_confirm_box), qc_btns);
    gtk_widget_set_visible(st->quit_confirm_box, FALSE);

    GtkWidget* footer = gtk_label_new("VAAPI · VKMS · ChaCha20");
    gtk_widget_add_css_class(footer, "footer-cap");
    gtk_widget_set_halign(footer, GTK_ALIGN_START);

    gtk_box_append(GTK_BOX(sidebar), brand_row);
    gtk_box_append(GTK_BOX(sidebar), bsub);
    gtk_box_append(GTK_BOX(sidebar), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(sidebar), st->nav_host_btn);
    gtk_box_append(GTK_BOX(sidebar), st->nav_conn_btn);
    gtk_box_append(GTK_BOX(sidebar), nav_spacer);
    gtk_box_append(GTK_BOX(sidebar), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(sidebar), st->quit_btn);
    gtk_box_append(GTK_BOX(sidebar), st->quit_confirm_box);
    gtk_box_append(GTK_BOX(sidebar), footer);

    // ================= MAIN STACK =================
    st->stack = gtk_stack_new();
    gtk_widget_set_hexpand(st->stack, TRUE);
    gtk_widget_set_vexpand(st->stack, TRUE);

    // ================= HOST PAGE =================
    GtkWidget* host_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(host_page, 18);
    gtk_widget_set_margin_bottom(host_page, 18);
    gtk_widget_set_margin_start(host_page, 20);
    gtk_widget_set_margin_end(host_page, 20);

    // Top Header
    GtkWidget* hp_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* hp_title = gtk_label_new("Linux Host");
    gtk_widget_add_css_class(hp_title, "page-title");
    gtk_widget_set_halign(hp_title, GTK_ALIGN_START);

    st->host_status_label = gtk_label_new("Offline");
    gtk_widget_add_css_class(st->host_status_label, "pill-idle");

    GtkWidget* hdr_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(hdr_spacer, TRUE);

    st->host_switch = gtk_switch_new();
    gtk_widget_set_valign(st->host_switch, GTK_ALIGN_CENTER);
    g_signal_connect(st->host_switch, "state-set", G_CALLBACK(on_host_switch_state), st);

    gtk_box_append(GTK_BOX(hp_hdr), hp_title);
    gtk_box_append(GTK_BOX(hp_hdr), st->host_status_label);
    gtk_box_append(GTK_BOX(hp_hdr), hdr_spacer);
    gtk_box_append(GTK_BOX(hp_hdr), st->host_switch);
    gtk_box_append(GTK_BOX(host_page), hp_hdr);

    // Access & Pairing Plate
    GtkWidget* pin_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(pin_card, "surface");

    GtkWidget* ep_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    auto ips = novadesk::get_local_lan_ips();
    std::string ip_str = (ips.empty() ? std::string("127.0.0.1") : ips[0]) +
                         ":" + std::to_string(novadesk::kControlPort) +
                         "  ·  ~/Downloads/RaguDesk";
    st->ip_label = gtk_label_new(ip_str.c_str());
    gtk_widget_add_css_class(st->ip_label, "mono-info");
    gtk_widget_set_halign(st->ip_label, GTK_ALIGN_START);
    gtk_widget_set_hexpand(st->ip_label, TRUE);

    st->trusted_label = gtk_label_new("0 paired devices");
    gtk_widget_add_css_class(st->trusted_label, "subtitle");
    GtkWidget* rev_btn = gtk_button_new_with_label("Revoke");
    gtk_widget_add_css_class(rev_btn, "secondary-btn");
    g_signal_connect(rev_btn, "clicked", G_CALLBACK(on_revoke_paired_clicked), st);

    gtk_box_append(GTK_BOX(ep_row), st->ip_label);
    gtk_box_append(GTK_BOX(ep_row), st->trusted_label);
    gtk_box_append(GTK_BOX(ep_row), rev_btn);
    gtk_box_append(GTK_BOX(pin_card), ep_row);

    GtkWidget* pin_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(pin_box, "pin-plate");
    GtkWidget* pin_k = gtk_label_new("ACCESS PIN");
    gtk_widget_add_css_class(pin_k, "section-k");
    std::string init_pin = novadesk::load_or_create_host_pin();
    st->pin_label = gtk_label_new(init_pin.c_str());
    gtk_widget_add_css_class(st->pin_label, "pin-digits");
    gtk_widget_set_hexpand(st->pin_label, TRUE);
    gtk_widget_set_halign(st->pin_label, GTK_ALIGN_START);
    gtk_widget_set_margin_start(st->pin_label, 8);

    GtkWidget* copy_btn = gtk_button_new_with_label("Copy");
    gtk_widget_add_css_class(copy_btn, "secondary-btn");
    g_signal_connect(copy_btn, "clicked", G_CALLBACK(on_copy_pin_clicked), st);

    GtkWidget* regen_btn = gtk_button_new_with_label("New PIN");
    gtk_widget_add_css_class(regen_btn, "secondary-btn");
    g_signal_connect(regen_btn, "clicked", G_CALLBACK(on_regen_pin_clicked), st);

    gtk_box_append(GTK_BOX(pin_box), pin_k);
    gtk_box_append(GTK_BOX(pin_box), st->pin_label);
    gtk_box_append(GTK_BOX(pin_box), copy_btn);
    gtk_box_append(GTK_BOX(pin_box), regen_btn);
    gtk_box_append(GTK_BOX(pin_card), pin_box);
    gtk_box_append(GTK_BOX(host_page), pin_card);

    // 4-Tile Live Telemetry Strip
    GtkWidget* metrics_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_set_homogeneous(GTK_BOX(metrics_row), TRUE);
    gtk_box_append(GTK_BOX(metrics_row), make_metric_tile("DISPLAY", "Standby", &st->metric_res_val));
    gtk_box_append(GTK_BOX(metrics_row), make_metric_tile("FRAME RATE", "—", &st->metric_fps_val));
    gtk_box_append(GTK_BOX(metrics_row), make_metric_tile("ENCODE", "—", &st->metric_enc_val));
    gtk_box_append(GTK_BOX(metrics_row), make_metric_tile("BITRATE", "—", &st->metric_bw_val));
    gtk_box_append(GTK_BOX(host_page), metrics_row);

    // Compact Session + Virtual Display Status Line
    GtkWidget* cap_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    st->host_stats_label = gtk_label_new("Waiting for incoming connection...");
    gtk_widget_add_css_class(st->host_stats_label, "mono-info");
    gtk_widget_set_halign(st->host_stats_label, GTK_ALIGN_START);
    gtk_widget_set_hexpand(st->host_stats_label, TRUE);
    st->vdisp_status_label = gtk_label_new("Virtual Display Ready");
    gtk_widget_add_css_class(st->vdisp_status_label, "mono-info");
    gtk_widget_set_halign(st->vdisp_status_label, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(cap_row), st->host_stats_label);
    gtk_box_append(GTK_BOX(cap_row), st->vdisp_status_label);
    gtk_box_append(GTK_BOX(host_page), cap_row);

    // 2-Column Display + Stream Grid
    GtkWidget* cfg_grid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(cfg_grid), TRUE);

    // Left Card: DISPLAY
    GtkWidget* disp_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_add_css_class(disp_card, "surface");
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
    gtk_widget_set_size_request(st->host_custom_w_entry, 68, -1);
    st->host_custom_h_entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(st->host_custom_h_entry), "1200");
    gtk_widget_set_size_request(st->host_custom_h_entry, 68, -1);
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

    // Right Card: STREAM
    GtkWidget* stream_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    gtk_widget_add_css_class(stream_card, "surface");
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
    gtk_scale_set_draw_value(GTK_SCALE(st->host_bitrate_scale), TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(st->host_bitrate_scale), GTK_POS_RIGHT);
    gtk_box_append(GTK_BOX(stream_card), make_labeled_row("Bitrate (Mbps)", st->host_bitrate_scale));

    st->host_audio_switch = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(st->host_audio_switch), TRUE);
    gtk_box_append(GTK_BOX(stream_card), make_labeled_row("System Audio", st->host_audio_switch));

    gtk_box_append(GTK_BOX(cfg_grid), disp_card);
    gtk_box_append(GTK_BOX(cfg_grid), stream_card);
    gtk_box_append(GTK_BOX(host_page), cfg_grid);

    gtk_stack_add_named(GTK_STACK(st->stack), host_page, "host");

    // ================= CONNECT PAGE =================
    GtkWidget* conn_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(conn_page, 18);
    gtk_widget_set_margin_bottom(conn_page, 18);
    gtk_widget_set_margin_start(conn_page, 20);
    gtk_widget_set_margin_end(conn_page, 20);

    GtkWidget* cp_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget* cp_title = gtk_label_new("Connect to Remote");
    gtk_widget_add_css_class(cp_title, "page-title");
    gtk_widget_set_hexpand(cp_title, TRUE);
    gtk_widget_set_halign(cp_title, GTK_ALIGN_START);
    GtkWidget* ref_btn = gtk_button_new_with_label("Scan LAN");
    gtk_widget_add_css_class(ref_btn, "secondary-btn");
    g_signal_connect(ref_btn, "clicked", G_CALLBACK(on_refresh_disc_clicked), st);
    gtk_box_append(GTK_BOX(cp_hdr), cp_title);
    gtk_box_append(GTK_BOX(cp_hdr), ref_btn);
    gtk_box_append(GTK_BOX(conn_page), cp_hdr);

    GtkWidget* disc_scroll = gtk_scrolled_window_new();
    gtk_widget_set_size_request(disc_scroll, -1, 130);
    st->disc_list = gtk_list_box_new();
    g_signal_connect(st->disc_list, "row-activated", G_CALLBACK(on_disc_row_activated), st);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(disc_scroll), st->disc_list);
    gtk_box_append(GTK_BOX(conn_page), disc_scroll);

    GtkWidget* ccard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(ccard, "surface");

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

    gtk_box_append(GTK_BOX(conn_page), ccard);
    gtk_stack_add_named(GTK_STACK(st->stack), conn_page, "connect");

    gtk_box_append(GTK_BOX(shell), sidebar);
    gtk_box_append(GTK_BOX(shell), st->stack);
    gtk_window_set_child(GTK_WINDOW(win), shell);

    gtk_switch_set_active(GTK_SWITCH(st->host_switch), TRUE);
    st->scanner.start([st](const std::vector<novadesk::DiscoveredHost>& list) {
        std::lock_guard<std::mutex> lk(st->disc_mu);
        st->discovered = list;
        st->disc_dirty = true;
    });

    g_timeout_add(450, on_ui_tick, st);
    gtk_window_present(GTK_WINDOW(win));
}

gboolean on_unix_quit(gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    perform_real_quit(st);
    return G_SOURCE_REMOVE;
}

} // namespace

int main(int argc, char** argv) {
    novadesk::ensure_x11_threads();
    AppState state;
    state.exe_dir = get_self_dir();
    {
        novadesk::X11ScreenCapture probe;
        state.displays = probe.list_displays();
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
