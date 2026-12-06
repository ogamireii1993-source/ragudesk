#include "wayland_portal.hpp"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

namespace novadesk {

namespace {

constexpr const char* kPortalBusName = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalObjPath = "/org/freedesktop/portal/desktop";
constexpr const char* kRemoteDesktopIface = "org.freedesktop.portal.RemoteDesktop";
constexpr const char* kScreenCastIface = "org.freedesktop.portal.ScreenCast";
constexpr const char* kRequestIface = "org.freedesktop.portal.Request";
constexpr const char* kSessionIface = "org.freedesktop.portal.Session";

std::atomic<uint64_t> g_token_counter{1};

std::string make_token(const char* prefix) {
    uint64_t id = g_token_counter.fetch_add(1, std::memory_order_relaxed);
    return std::string(prefix) + "_" + std::to_string(getpid()) + "_" + std::to_string(id);
}

std::string sanitize_dbus_sender(const char* unique_name) {
    if (!unique_name) return "";
    std::string s(unique_name);
    if (!s.empty() && s[0] == ':') s.erase(s.begin());
    for (char& ch : s) {
        if (ch == '.') ch = '_';
    }
    return s;
}

std::string config_dir_path() {
    if (const char* ov = std::getenv("RAGUDESK_CONFIG_DIR"); ov && *ov) {
        return std::string(ov);
    }
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::string(xdg) + "/ragudesk";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::string(home) + "/.config/ragudesk";
    }
    return "/tmp/ragudesk";
}

struct PortalResponseWait {
    GMainContext* ctx = nullptr;
    GMainLoop* loop = nullptr;
    std::string expected_path;
    std::string actual_path;
    bool got_response = false;
    bool timed_out = false;
    uint32_t response_code = 2;
    GVariant* results = nullptr;
};

void on_portal_response_signal(GDBusConnection*,
                               const gchar*,
                               const gchar* object_path,
                               const gchar*,
                               const gchar*,
                               GVariant* parameters,
                               gpointer user_data) {
    auto* w = static_cast<PortalResponseWait*>(user_data);
    if (!w || !object_path || w->got_response) return;

    bool match = (!w->actual_path.empty() && w->actual_path == object_path) ||
                 (!w->expected_path.empty() && w->expected_path == object_path);
    if (!match) return;

    guint32 code = 2;
    GVariant* dict = nullptr;
    g_variant_get(parameters, "(u@a{sv})", &code, &dict);
    w->response_code = code;
    w->results = dict; // transfer full
    w->got_response = true;
    if (w->loop && g_main_loop_is_running(w->loop)) {
        g_main_loop_quit(w->loop);
    }
}

gboolean on_portal_timeout(gpointer user_data) {
    auto* w = static_cast<PortalResponseWait*>(user_data);
    if (w) {
        w->timed_out = true;
        if (w->loop && g_main_loop_is_running(w->loop)) {
            g_main_loop_quit(w->loop);
        }
    }
    return G_SOURCE_REMOVE;
}

bool call_portal_request(GDBusConnection* conn,
                         const char* iface,
                         const char* method,
                         GVariant* params,
                         const std::string& handle_token,
                         int timeout_secs,
                         uint32_t& out_response_code,
                         GVariant** out_results,
                         std::string& out_error) {
    out_response_code = 2;
    if (out_results) *out_results = nullptr;

    GMainContext* ctx = g_main_context_new();
    g_main_context_push_thread_default(ctx);
    GMainLoop* loop = g_main_loop_new(ctx, FALSE);

    PortalResponseWait wait;
    wait.ctx = ctx;
    wait.loop = loop;
    std::string sender = sanitize_dbus_sender(g_dbus_connection_get_unique_name(conn));
    if (!sender.empty() && !handle_token.empty()) {
        wait.expected_path = "/org/freedesktop/portal/desktop/request/" + sender + "/" + handle_token;
    }

    guint sub_id = g_dbus_connection_signal_subscribe(
        conn,
        kPortalBusName,
        kRequestIface,
        "Response",
        nullptr,
        nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_portal_response_signal,
        &wait,
        nullptr);

    GError* err = nullptr;
    GVariant* reply = g_dbus_connection_call_sync(
        conn,
        kPortalBusName,
        kPortalObjPath,
        iface,
        method,
        params, // consumed
        G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE,
        10000,
        nullptr,
        &err);

    if (!reply) {
        out_error = std::string(iface) + "." + method + " failed: " +
                    (err ? err->message : "unknown D-Bus error");
        if (err) g_error_free(err);
        g_dbus_connection_signal_unsubscribe(conn, sub_id);
        g_main_loop_unref(loop);
        g_main_context_pop_thread_default(ctx);
        g_main_context_unref(ctx);
        return false;
    }

    const gchar* req_path = nullptr;
    g_variant_get(reply, "(&o)", &req_path);
    if (req_path) wait.actual_path = req_path;
    g_variant_unref(reply);

    // Pump queued D-Bus events once in case Response already arrived during call_sync
    while (!wait.got_response && g_main_context_iteration(ctx, FALSE)) {}

    if (!wait.got_response) {
        GSource* tsrc = g_timeout_source_new_seconds(static_cast<guint>(timeout_secs));
        g_source_set_callback(tsrc, on_portal_timeout, &wait, nullptr);
        guint tid = g_source_attach(tsrc, ctx);
        g_source_unref(tsrc);

        g_main_loop_run(loop);

        if (!wait.timed_out) {
            if (GSource* s = g_main_context_find_source_by_id(ctx, tid)) {
                g_source_destroy(s);
            }
        }
    }

    g_dbus_connection_signal_unsubscribe(conn, sub_id);
    g_main_loop_unref(loop);
    g_main_context_pop_thread_default(ctx);
    g_main_context_unref(ctx);

    if (wait.timed_out && !wait.got_response) {
        out_error = std::string(iface) + "." + method + " timed out waiting for portal response";
        if (wait.results) g_variant_unref(wait.results);
        return false;
    }

    if (!wait.got_response) {
        out_error = std::string(iface) + "." + method + " did not receive Response signal";
        if (wait.results) g_variant_unref(wait.results);
        return false;
    }

    out_response_code = wait.response_code;
    if (out_results) {
        *out_results = wait.results;
    } else if (wait.results) {
        g_variant_unref(wait.results);
    }
    return true;
}

std::vector<PortalStreamInfo> parse_streams_variant(GVariant* results) {
    std::vector<PortalStreamInfo> out;
    if (!results) return out;

    GVariant* streams_v = g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})"));
    if (!streams_v) return out;

    GVariantIter iter;
    g_variant_iter_init(&iter, streams_v);
    guint32 node_id = 0;
    GVariant* props = nullptr;
    while (g_variant_iter_loop(&iter, "(u@a{sv})", &node_id, &props)) {
        PortalStreamInfo info;
        info.node_id = node_id;

        gint32 sx = 0, sy = 0;
        if (g_variant_lookup(props, "position", "(ii)", &sx, &sy)) {
            info.x = sx;
            info.y = sy;
        }
        gint32 sw = 0, sh = 0;
        if (g_variant_lookup(props, "size", "(ii)", &sw, &sh)) {
            if (sw > 0) info.width = static_cast<uint32_t>(sw);
            if (sh > 0) info.height = static_cast<uint32_t>(sh);
        }
        guint32 stype = 1;
        if (g_variant_lookup(props, "source_type", "u", &stype)) {
            info.source_type = stype;
        }
        const gchar* map_id = nullptr;
        if (g_variant_lookup(props, "mapping_id", "&s", &map_id) && map_id) {
            info.mapping_id = map_id;
        }
        out.push_back(std::move(info));
    }
    g_variant_unref(streams_v);
    return out;
}

std::string parse_string_prop(GVariant* results, const char* key) {
    if (!results) return "";
    const gchar* val = nullptr;
    if (g_variant_lookup(results, key, "&s", &val) && val) {
        return std::string(val);
    }
    return "";
}

bool error_looks_unsupported(const std::string& err) {
    return err.find("UnknownMethod") != std::string::npos ||
           err.find("UnknownInterface") != std::string::npos ||
           err.find("UnknownObject") != std::string::npos ||
           err.find("NotSupported") != std::string::npos;
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

uint32_t query_dbus_u32_prop(GDBusConnection* conn, const char* iface,
                             const char* prop_name, uint32_t fallback_val,
                             bool* out_ok = nullptr) {
    if (!conn) {
        if (out_ok) *out_ok = false;
        return fallback_val;
    }
    GError* err = nullptr;
    GVariant* reply = g_dbus_connection_call_sync(
        conn,
        kPortalBusName,
        kPortalObjPath,
        "org.freedesktop.DBus.Properties",
        "Get",
        g_variant_new("(ss)", iface, prop_name),
        G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE,
        1500,
        nullptr,
        &err);
    if (!reply) {
        if (err) g_error_free(err);
        if (out_ok) *out_ok = false;
        return fallback_val;
    }
    GVariant* inner = nullptr;
    g_variant_get(reply, "(v)", &inner);
    uint32_t val = fallback_val;
    bool ok = false;
    if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32)) {
        val = g_variant_get_uint32(inner);
        ok = true;
    }
    if (inner) g_variant_unref(inner);
    g_variant_unref(reply);
    if (out_ok) *out_ok = ok;
    return val;
}

uint32_t pick_portal_cursor_mode(uint32_t avail_cursors, const std::string& desktop_family) {
    if (const char* ov = std::getenv("RAGUDESK_WAYLAND_CURSOR_MODE"); ov && *ov) {
        std::string v = to_lower_ascii(ov);
        if (v == "embedded" && (avail_cursors & 2u)) return 2u;
        if (v == "hidden" && (avail_cursors & 1u)) return 1u;
    }
    // On native Wayland GNOME/KDE, XFixes cannot inspect non-XWayland cursors,
    // so embedding the cursor keeps the pointer visible everywhere.
    if (desktop_family == "gnome" || desktop_family == "kde") {
        if (avail_cursors & 2u) return 2u;
        if (avail_cursors & 1u) return 1u;
        return 2u;
    }
    if (avail_cursors & 1u) return 1u;
    if (avail_cursors & 2u) return 2u;
    return 1u;
}

} // namespace

std::string detect_wayland_desktop_family() {
    std::string combined;
    if (const char* d = std::getenv("XDG_CURRENT_DESKTOP")) combined += d;
    combined.push_back(':');
    if (const char* s = std::getenv("XDG_SESSION_DESKTOP")) combined += s;
    std::string lower = to_lower_ascii(combined);

    if (lower.find("gnome") != std::string::npos ||
        lower.find("ubuntu") != std::string::npos ||
        lower.find("pop") != std::string::npos ||
        lower.find("unity") != std::string::npos ||
        lower.find("zorin") != std::string::npos) {
        return "gnome";
    }
    if (lower.find("kde") != std::string::npos ||
        lower.find("plasma") != std::string::npos) {
        return "kde";
    }
    if (lower.find("hyprland") != std::string::npos ||
        lower.find("sway") != std::string::npos ||
        lower.find("labwc") != std::string::npos ||
        lower.find("wlroots") != std::string::npos ||
        lower.find("wayfire") != std::string::npos ||
        lower.find("river") != std::string::npos ||
        lower.find("niri") != std::string::npos) {
        return "wlroots";
    }
    return "other";
}

PortalProbeInfo probe_wayland_portal_info() {
    PortalProbeInfo info;
    info.has_restore_token = !load_wayland_restore_token().empty();

    GError* err = nullptr;
    GDBusConnection* conn = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!conn) {
        info.error = err ? err->message : "D-Bus session bus unavailable";
        if (err) g_error_free(err);
        return info;
    }
    info.dbus_connected = true;

    bool rd_ok = false;
    bool sc_ok = false;
    info.remotedesktop_version = query_dbus_u32_prop(conn, kRemoteDesktopIface, "version", 0u, &rd_ok);
    info.screencast_version = query_dbus_u32_prop(conn, kScreenCastIface, "version", 0u, &sc_ok);
    info.portal_present = rd_ok || sc_ok;
    if (sc_ok) {
        info.available_source_types = query_dbus_u32_prop(conn, kScreenCastIface, "AvailableSourceTypes", 0u);
        info.available_cursor_modes = query_dbus_u32_prop(conn, kScreenCastIface, "AvailableCursorModes", 0u);
    } else {
        info.error = "org.freedesktop.portal.Desktop not responding on session bus";
    }
    g_object_unref(conn);
    return info;
}

std::string wayland_restore_token_path() {
    return config_dir_path() + "/wayland_restore_token";
}

std::string load_wayland_restore_token() {
    std::ifstream in(wayland_restore_token_path());
    if (!in.is_open()) return "";
    std::string tok;
    std::getline(in, tok);
    while (!tok.empty() && (tok.back() == '\r' || tok.back() == '\n' || tok.back() == ' ')) {
        tok.pop_back();
    }
    return tok;
}

bool save_wayland_restore_token(const std::string& token) {
    if (token.empty()) return false;
    std::error_code ec;
    std::string path = wayland_restore_token_path();
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out.is_open()) return false;
        out << token << "\n";
    }
    ::chmod(tmp.c_str(), 0600);
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    ::chmod(path.c_str(), 0600);
    return true;
}

void clear_wayland_restore_token() {
    std::error_code ec;
    std::filesystem::remove(wayland_restore_token_path(), ec);
}

WaylandPortalSession::~WaylandPortalSession() {
    close();
}

uint32_t WaylandPortalSession::query_portal_u32_prop_locked(const char* iface,
                                                                const char* prop_name,
                                                                uint32_t fallback_val) {
    return query_dbus_u32_prop(conn_, iface, prop_name, fallback_val);
}

uint32_t WaylandPortalSession::query_screencast_u32_prop_locked(const char* prop_name,
                                                                  uint32_t fallback_val) {
    return query_portal_u32_prop_locked(kScreenCastIface, prop_name, fallback_val);
}

bool WaylandPortalSession::start_combined_locked(bool prefer_virtual,
                                                 const std::string& restore_token,
                                                 bool& user_cancelled,
                                                 bool& invalid_token_suspected) {
    user_cancelled = false;
    invalid_token_suspected = false;

    const std::string desktop_family = detect_wayland_desktop_family();
    const uint32_t rd_ver = query_portal_u32_prop_locked(kRemoteDesktopIface, "version", 1u);
    uint32_t avail_sources = query_screencast_u32_prop_locked("AvailableSourceTypes", 1u);
    uint32_t avail_cursors = query_screencast_u32_prop_locked("AvailableCursorModes", 2u);

    // 1. RemoteDesktop.CreateSession
    std::string h_tok = make_token("ragu_rd_create");
    std::string s_tok = make_token("ragu_rd_sess");
    GVariantBuilder b1;
    g_variant_builder_init(&b1, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b1, "{sv}", "handle_token", g_variant_new_string(h_tok.c_str()));
    g_variant_builder_add(&b1, "{sv}", "session_handle_token", g_variant_new_string(s_tok.c_str()));

    uint32_t rc = 2;
    GVariant* res = nullptr;
    std::string err;
    if (!call_portal_request(conn_, kRemoteDesktopIface, "CreateSession",
                             g_variant_new("(a{sv})", &b1), h_tok, 15, rc, &res, err)) {
        last_error_ = err;
        return false;
    }
    if (rc != 0 || !res) {
        user_cancelled = (rc == 1);
        last_error_ = "RemoteDesktop.CreateSession rejected (code=" + std::to_string(rc) + ")";
        if (res) g_variant_unref(res);
        return false;
    }
    session_handle_ = parse_string_prop(res, "session_handle");
    g_variant_unref(res);
    res = nullptr;
    if (session_handle_.empty()) {
        last_error_ = "RemoteDesktop.CreateSession returned empty session_handle";
        return false;
    }

    // 2. RemoteDesktop.SelectDevices (persist_mode & restore_token go ONLY here, when version >= 2)
    h_tok = make_token("ragu_rd_dev");
    GVariantBuilder b2;
    g_variant_builder_init(&b2, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b2, "{sv}", "handle_token", g_variant_new_string(h_tok.c_str()));
    g_variant_builder_add(&b2, "{sv}", "types", g_variant_new_uint32(1u | 2u)); // Keyboard | Pointer
    if (rd_ver >= 2u) {
        g_variant_builder_add(&b2, "{sv}", "persist_mode", g_variant_new_uint32(2u));
        if (!restore_token.empty()) {
            g_variant_builder_add(&b2, "{sv}", "restore_token", g_variant_new_string(restore_token.c_str()));
        }
    }

    if (!call_portal_request(conn_, kRemoteDesktopIface, "SelectDevices",
                             g_variant_new("(oa{sv})", session_handle_.c_str(), &b2),
                             h_tok, 15, rc, &res, err)) {
        last_error_ = err;
        return false;
    }
    if (res) g_variant_unref(res);
    res = nullptr;
    if (rc != 0) {
        user_cancelled = (rc == 1);
        invalid_token_suspected = (!restore_token.empty() && rc == 2);
        last_error_ = "RemoteDesktop.SelectDevices rejected (code=" + std::to_string(rc) + ")";
        return false;
    }

    // 3. ScreenCast.SelectSources (NO persist_mode/restore_token in combined session)
    uint32_t src_types = 1u; // MONITOR
    if (prefer_virtual && (avail_sources & 4u)) {
        src_types = 1u | 4u; // MONITOR | VIRTUAL
    }
    uint32_t cursor_mode = pick_portal_cursor_mode(avail_cursors, desktop_family);
    cursor_embedded_ = (cursor_mode == 2u);
    const gboolean allow_multiple = (desktop_family == "gnome" || desktop_family == "kde") ? TRUE : FALSE;

    h_tok = make_token("ragu_sc_src");
    GVariantBuilder b3;
    g_variant_builder_init(&b3, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b3, "{sv}", "handle_token", g_variant_new_string(h_tok.c_str()));
    g_variant_builder_add(&b3, "{sv}", "types", g_variant_new_uint32(src_types));
    g_variant_builder_add(&b3, "{sv}", "multiple", g_variant_new_boolean(allow_multiple));
    g_variant_builder_add(&b3, "{sv}", "cursor_mode", g_variant_new_uint32(cursor_mode));

    if (!call_portal_request(conn_, kScreenCastIface, "SelectSources",
                             g_variant_new("(oa{sv})", session_handle_.c_str(), &b3),
                             h_tok, 15, rc, &res, err)) {
        last_error_ = err;
        return false;
    }
    if (res) g_variant_unref(res);
    res = nullptr;
    if (rc != 0) {
        user_cancelled = (rc == 1);
        last_error_ = "ScreenCast.SelectSources rejected (code=" + std::to_string(rc) + ")";
        return false;
    }

    // 4. RemoteDesktop.Start (interactive dialog if no restore_token)
    h_tok = make_token("ragu_rd_start");
    GVariantBuilder b4;
    g_variant_builder_init(&b4, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b4, "{sv}", "handle_token", g_variant_new_string(h_tok.c_str()));

    if (!call_portal_request(conn_, kRemoteDesktopIface, "Start",
                             g_variant_new("(osa{sv})", session_handle_.c_str(), "", &b4),
                             h_tok, 90, rc, &res, err)) {
        last_error_ = err;
        return false;
    }
    if (rc != 0 || !res) {
        user_cancelled = (rc == 1);
        invalid_token_suspected = (!restore_token.empty() && rc == 2);
        last_error_ = (rc == 1)
                          ? "User cancelled Wayland portal screen share prompt"
                          : "RemoteDesktop.Start failed (code=" + std::to_string(rc) + ")";
        if (res) g_variant_unref(res);
        return false;
    }

    guint32 devs = 0;
    if (g_variant_lookup(res, "devices", "u", &devs)) {
        portal_devices_ = devs;
    }
    streams_ = parse_streams_variant(res);
    std::string new_tok = parse_string_prop(res, "restore_token");
    if (!new_tok.empty()) {
        save_wayland_restore_token(new_tok);
    }
    g_variant_unref(res);
    res = nullptr;

    if (streams_.empty()) {
        last_error_ = "RemoteDesktop.Start returned zero PipeWire streams";
        return false;
    }

    // 5. ScreenCast.OpenPipeWireRemote
    GVariantBuilder b5;
    g_variant_builder_init(&b5, G_VARIANT_TYPE("a{sv}"));
    GError* gerr = nullptr;
    GUnixFDList* fd_list = nullptr;
    GVariant* fd_reply = g_dbus_connection_call_with_unix_fd_list_sync(
        conn_,
        kPortalBusName,
        kPortalObjPath,
        kScreenCastIface,
        "OpenPipeWireRemote",
        g_variant_new("(oa{sv})", session_handle_.c_str(), &b5),
        G_VARIANT_TYPE("(h)"),
        G_DBUS_CALL_FLAGS_NONE,
        10000,
        nullptr,
        &fd_list,
        nullptr,
        &gerr);
    if (!fd_reply) {
        last_error_ = std::string("OpenPipeWireRemote failed: ") + (gerr ? gerr->message : "unknown");
        if (gerr) g_error_free(gerr);
        return false;
    }
    gint32 fd_idx = -1;
    g_variant_get(fd_reply, "(h)", &fd_idx);
    g_variant_unref(fd_reply);

    if (fd_list && fd_idx >= 0) {
        GError* ferr = nullptr;
        pw_fd_ = g_unix_fd_list_get(fd_list, fd_idx, &ferr);
        if (ferr) {
            last_error_ = ferr->message;
            g_error_free(ferr);
        }
    }
    if (fd_list) g_object_unref(fd_list);

    if (pw_fd_ < 0) {
        if (last_error_.empty()) last_error_ = "OpenPipeWireRemote returned invalid FD";
        return false;
    }
    return true;
}

bool WaylandPortalSession::start_screencast_only_locked(bool prefer_virtual,
                                                         const std::string& restore_token,
                                                         bool& user_cancelled,
                                                         bool& invalid_token_suspected) {
    user_cancelled = false;
    invalid_token_suspected = false;
    portal_devices_ = 0;

    const std::string desktop_family = detect_wayland_desktop_family();
    const uint32_t sc_ver = query_screencast_u32_prop_locked("version", 1u);
    uint32_t avail_sources = query_screencast_u32_prop_locked("AvailableSourceTypes", 1u);
    uint32_t avail_cursors = query_screencast_u32_prop_locked("AvailableCursorModes", 2u);

    std::string h_tok = make_token("ragu_sc_create");
    std::string s_tok = make_token("ragu_sc_sess");
    GVariantBuilder b1;
    g_variant_builder_init(&b1, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b1, "{sv}", "handle_token", g_variant_new_string(h_tok.c_str()));
    g_variant_builder_add(&b1, "{sv}", "session_handle_token", g_variant_new_string(s_tok.c_str()));

    uint32_t rc = 2;
    GVariant* res = nullptr;
    std::string err;
    if (!call_portal_request(conn_, kScreenCastIface, "CreateSession",
                             g_variant_new("(a{sv})", &b1), h_tok, 15, rc, &res, err)) {
        last_error_ = err;
        return false;
    }
    if (rc != 0 || !res) {
        user_cancelled = (rc == 1);
        last_error_ = "ScreenCast.CreateSession rejected (code=" + std::to_string(rc) + ")";
        if (res) g_variant_unref(res);
        return false;
    }
    session_handle_ = parse_string_prop(res, "session_handle");
    g_variant_unref(res);
    res = nullptr;
    if (session_handle_.empty()) {
        last_error_ = "ScreenCast.CreateSession returned empty session_handle";
        return false;
    }

    uint32_t src_types = (prefer_virtual && (avail_sources & 4u)) ? (1u | 4u) : 1u;
    uint32_t cursor_mode = pick_portal_cursor_mode(avail_cursors, desktop_family);
    cursor_embedded_ = (cursor_mode == 2u);
    const gboolean allow_multiple = (desktop_family == "gnome" || desktop_family == "kde") ? TRUE : FALSE;

    h_tok = make_token("ragu_sc_src2");
    GVariantBuilder b2;
    g_variant_builder_init(&b2, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b2, "{sv}", "handle_token", g_variant_new_string(h_tok.c_str()));
    g_variant_builder_add(&b2, "{sv}", "types", g_variant_new_uint32(src_types));
    g_variant_builder_add(&b2, "{sv}", "multiple", g_variant_new_boolean(allow_multiple));
    g_variant_builder_add(&b2, "{sv}", "cursor_mode", g_variant_new_uint32(cursor_mode));
    if (sc_ver >= 4u) {
        g_variant_builder_add(&b2, "{sv}", "persist_mode", g_variant_new_uint32(2u));
        if (!restore_token.empty()) {
            g_variant_builder_add(&b2, "{sv}", "restore_token", g_variant_new_string(restore_token.c_str()));
        }
    }

    if (!call_portal_request(conn_, kScreenCastIface, "SelectSources",
                             g_variant_new("(oa{sv})", session_handle_.c_str(), &b2),
                             h_tok, 15, rc, &res, err)) {
        last_error_ = err;
        return false;
    }
    if (res) g_variant_unref(res);
    res = nullptr;
    if (rc != 0) {
        user_cancelled = (rc == 1);
        invalid_token_suspected = (!restore_token.empty() && rc == 2);
        last_error_ = "ScreenCast.SelectSources rejected (code=" + std::to_string(rc) + ")";
        return false;
    }

    h_tok = make_token("ragu_sc_start");
    GVariantBuilder b3;
    g_variant_builder_init(&b3, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&b3, "{sv}", "handle_token", g_variant_new_string(h_tok.c_str()));

    if (!call_portal_request(conn_, kScreenCastIface, "Start",
                             g_variant_new("(osa{sv})", session_handle_.c_str(), "", &b3),
                             h_tok, 90, rc, &res, err)) {
        last_error_ = err;
        return false;
    }
    if (rc != 0 || !res) {
        user_cancelled = (rc == 1);
        invalid_token_suspected = (!restore_token.empty() && rc == 2);
        last_error_ = (rc == 1)
                          ? "User cancelled Wayland ScreenCast prompt"
                          : "ScreenCast.Start failed (code=" + std::to_string(rc) + ")";
        if (res) g_variant_unref(res);
        return false;
    }

    streams_ = parse_streams_variant(res);
    std::string new_tok = parse_string_prop(res, "restore_token");
    if (!new_tok.empty()) {
        save_wayland_restore_token(new_tok);
    }
    g_variant_unref(res);
    res = nullptr;

    if (streams_.empty()) {
        last_error_ = "ScreenCast.Start returned zero PipeWire streams";
        return false;
    }

    GVariantBuilder b4;
    g_variant_builder_init(&b4, G_VARIANT_TYPE("a{sv}"));
    GError* gerr = nullptr;
    GUnixFDList* fd_list = nullptr;
    GVariant* fd_reply = g_dbus_connection_call_with_unix_fd_list_sync(
        conn_,
        kPortalBusName,
        kPortalObjPath,
        kScreenCastIface,
        "OpenPipeWireRemote",
        g_variant_new("(oa{sv})", session_handle_.c_str(), &b4),
        G_VARIANT_TYPE("(h)"),
        G_DBUS_CALL_FLAGS_NONE,
        10000,
        nullptr,
        &fd_list,
        nullptr,
        &gerr);
    if (!fd_reply) {
        last_error_ = std::string("OpenPipeWireRemote failed: ") + (gerr ? gerr->message : "unknown");
        if (gerr) g_error_free(gerr);
        return false;
    }
    gint32 fd_idx = -1;
    g_variant_get(fd_reply, "(h)", &fd_idx);
    g_variant_unref(fd_reply);

    if (fd_list && fd_idx >= 0) {
        GError* ferr = nullptr;
        pw_fd_ = g_unix_fd_list_get(fd_list, fd_idx, &ferr);
        if (ferr) {
            last_error_ = ferr->message;
            g_error_free(ferr);
        }
    }
    if (fd_list) g_object_unref(fd_list);

    return pw_fd_ >= 0;
}

bool WaylandPortalSession::ensure_started(bool prefer_virtual) {
    std::lock_guard<std::mutex> lk(mu_);
    if (pw_fd_ >= 0 && !streams_.empty()) {
        return true;
    }

    if (has_cancel_ts_) {
        auto now = std::chrono::steady_clock::now();
        if (now - last_cancel_ts_ < std::chrono::seconds(5)) {
            return false;
        }
    }

    close_locked();

    GError* err = nullptr;
    conn_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!conn_) {
        last_error_ = std::string("D-Bus session bus unavailable: ") + (err ? err->message : "unknown");
        if (err) g_error_free(err);
        return false;
    }

    std::string tok = load_wayland_restore_token();
    bool cancelled = false;
    bool bad_tok = false;

    if (start_combined_locked(prefer_virtual, tok, cancelled, bad_tok)) {
        return true;
    }
    if (bad_tok && !cancelled) {
        clear_wayland_restore_token();
        close_locked();
        conn_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
        if (conn_ && start_combined_locked(prefer_virtual, "", cancelled, bad_tok)) {
            return true;
        }
    }

    if (!cancelled && error_looks_unsupported(last_error_)) {
        close_locked();
        conn_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
        if (conn_) {
            if (start_screencast_only_locked(prefer_virtual, tok, cancelled, bad_tok)) {
                return true;
            }
            if (bad_tok && !cancelled) {
                clear_wayland_restore_token();
                close_locked();
                conn_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
                if (conn_ && start_screencast_only_locked(prefer_virtual, "", cancelled, bad_tok)) {
                    return true;
                }
            }
        }
    }

    if (cancelled) {
        has_cancel_ts_ = true;
        last_cancel_ts_ = std::chrono::steady_clock::now();
    }
    close_locked();
    return false;
}

void WaylandPortalSession::close_locked() {
    if (pw_fd_ >= 0) {
        ::close(pw_fd_);
        pw_fd_ = -1;
    }
    if (conn_ && !session_handle_.empty()) {
        GVariant* r = g_dbus_connection_call_sync(
            conn_,
            kPortalBusName,
            session_handle_.c_str(),
            kSessionIface,
            "Close",
            nullptr,
            nullptr,
            G_DBUS_CALL_FLAGS_NONE,
            1000,
            nullptr,
            nullptr);
        if (r) g_variant_unref(r);
    }
    session_handle_.clear();
    streams_.clear();
    portal_devices_ = 0;
    cursor_embedded_ = false;
    selected_stream_idx_ = 0;
    if (conn_) {
        g_object_unref(conn_);
        conn_ = nullptr;
    }
}

void WaylandPortalSession::close() {
    std::lock_guard<std::mutex> lk(mu_);
    close_locked();
}

int WaylandPortalSession::dup_pipewire_fd() const {
    std::lock_guard<std::mutex> lk(mu_);
    if (pw_fd_ < 0) return -1;
    return ::dup(pw_fd_);
}

std::vector<PortalStreamInfo> WaylandPortalSession::streams() const {
    std::lock_guard<std::mutex> lk(mu_);
    return streams_;
}

PortalStreamInfo WaylandPortalSession::active_stream(uint16_t idx) const {
    std::lock_guard<std::mutex> lk(mu_);
    if (streams_.empty()) return PortalStreamInfo{};
    return streams_[idx < streams_.size() ? idx : 0];
}

void WaylandPortalSession::set_selected_stream_index(uint16_t idx) {
    std::lock_guard<std::mutex> lk(mu_);
    selected_stream_idx_ = idx;
}

uint16_t WaylandPortalSession::selected_stream_index() const {
    std::lock_guard<std::mutex> lk(mu_);
    return selected_stream_idx_;
}

PortalStreamInfo WaylandPortalSession::active_selected_stream() const {
    std::lock_guard<std::mutex> lk(mu_);
    if (streams_.empty()) return PortalStreamInfo{};
    uint16_t idx = (selected_stream_idx_ < streams_.size()) ? selected_stream_idx_ : 0;
    return streams_[idx];
}

bool WaylandPortalSession::has_portal_pointer() const {
    std::lock_guard<std::mutex> lk(mu_);
    return conn_ != nullptr && !session_handle_.empty() && (portal_devices_ & 2u) != 0;
}

bool WaylandPortalSession::has_portal_keyboard() const {
    std::lock_guard<std::mutex> lk(mu_);
    return conn_ != nullptr && !session_handle_.empty() && (portal_devices_ & 1u) != 0;
}

bool WaylandPortalSession::cursor_embedded() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cursor_embedded_;
}

bool WaylandPortalSession::is_active() const {
    std::lock_guard<std::mutex> lk(mu_);
    return pw_fd_ >= 0 && !streams_.empty();
}

std::string WaylandPortalSession::last_error() const {
    std::lock_guard<std::mutex> lk(mu_);
    return last_error_;
}

void WaylandPortalSession::notify_pointer_motion(double dx, double dy) {
    GDBusConnection* c = nullptr;
    std::string sh;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!conn_ || session_handle_.empty() || (portal_devices_ & 2u) == 0) return;
        c = static_cast<GDBusConnection*>(g_object_ref(conn_));
        sh = session_handle_;
    }
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_dbus_connection_call(
        c, kPortalBusName, kPortalObjPath, kRemoteDesktopIface, "NotifyPointerMotion",
        g_variant_new("(oa{sv}dd)", sh.c_str(), &b, dx, dy),
        nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    g_object_unref(c);
}

void WaylandPortalSession::notify_pointer_motion_absolute(uint32_t node_id, double x, double y) {
    GDBusConnection* c = nullptr;
    std::string sh;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!conn_ || session_handle_.empty() || (portal_devices_ & 2u) == 0) return;
        c = static_cast<GDBusConnection*>(g_object_ref(conn_));
        sh = session_handle_;
    }
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_dbus_connection_call(
        c, kPortalBusName, kPortalObjPath, kRemoteDesktopIface, "NotifyPointerMotionAbsolute",
        g_variant_new("(oa{sv}udd)", sh.c_str(), &b, node_id, x, y),
        nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    g_object_unref(c);
}

void WaylandPortalSession::notify_pointer_button(int32_t evdev_btn, uint32_t state) {
    GDBusConnection* c = nullptr;
    std::string sh;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!conn_ || session_handle_.empty() || (portal_devices_ & 2u) == 0) return;
        c = static_cast<GDBusConnection*>(g_object_ref(conn_));
        sh = session_handle_;
    }
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_dbus_connection_call(
        c, kPortalBusName, kPortalObjPath, kRemoteDesktopIface, "NotifyPointerButton",
        g_variant_new("(oa{sv}iu)", sh.c_str(), &b, evdev_btn, state),
        nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    g_object_unref(c);
}

void WaylandPortalSession::notify_pointer_axis_discrete(uint32_t axis, int32_t steps) {
    GDBusConnection* c = nullptr;
    std::string sh;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!conn_ || session_handle_.empty() || (portal_devices_ & 2u) == 0) return;
        c = static_cast<GDBusConnection*>(g_object_ref(conn_));
        sh = session_handle_;
    }
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_dbus_connection_call(
        c, kPortalBusName, kPortalObjPath, kRemoteDesktopIface, "NotifyPointerAxisDiscrete",
        g_variant_new("(oa{sv}ui)", sh.c_str(), &b, axis, steps),
        nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    g_object_unref(c);
}

void WaylandPortalSession::notify_keyboard_keycode(int32_t evdev_key, uint32_t state) {
    GDBusConnection* c = nullptr;
    std::string sh;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!conn_ || session_handle_.empty() || (portal_devices_ & 1u) == 0) return;
        c = static_cast<GDBusConnection*>(g_object_ref(conn_));
        sh = session_handle_;
    }
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_dbus_connection_call(
        c, kPortalBusName, kPortalObjPath, kRemoteDesktopIface, "NotifyKeyboardKeycode",
        g_variant_new("(oa{sv}iu)", sh.c_str(), &b, evdev_key, state),
        nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    g_object_unref(c);
}

} // namespace novadesk
