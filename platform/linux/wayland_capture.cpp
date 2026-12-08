#include "wayland_capture.hpp"
#include "vulkan_dmabuf.hpp"
#include "x11_capture.hpp"

extern "C" {
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/raw-utils.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <wayland-client.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace novadesk {

namespace {

uint64_t now_us() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

void ensure_pw_init() {
    static std::once_flag once;
    std::call_once(once, []() { pw_init(nullptr, nullptr); });
}

constexpr uint32_t drm_fourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

bool find_executable_in_path(const char* name) {
    if (!name || !*name) return false;
    const char* path_env = std::getenv("PATH");
    if (!path_env) return false;
    std::string paths(path_env);
    size_t pos = 0;
    while (pos <= paths.size()) {
        size_t colon = paths.find(':', pos);
        std::string dir = (colon == std::string::npos) ? paths.substr(pos) : paths.substr(pos, colon - pos);
        if (!dir.empty()) {
            std::string full = dir + "/" + name;
            if (::access(full.c_str(), X_OK) == 0) return true;
        }
        if (colon == std::string::npos) break;
        pos = colon + 1;
    }
    return false;
}

bool run_cmd_capture(const char* prog, const std::vector<std::string>& args,
                     std::string* out_stdout, const std::string* stdin_data) {
    int out_pipe[2] = {-1, -1};
    int in_pipe[2] = {-1, -1};
    if (out_stdout && ::pipe(out_pipe) != 0) return false;
    if (stdin_data && ::pipe(in_pipe) != 0) {
        if (out_pipe[0] >= 0) {
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
        }
        return false;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        if (out_pipe[0] >= 0) {
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
        }
        if (in_pipe[0] >= 0) {
            ::close(in_pipe[0]);
            ::close(in_pipe[1]);
        }
        return false;
    }

    if (pid == 0) {
        int devnull = ::open("/dev/null", O_RDWR);
        if (out_stdout) {
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
        } else if (devnull >= 0) {
            ::dup2(devnull, STDOUT_FILENO);
        }
        if (stdin_data) {
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::close(in_pipe[0]);
            ::close(in_pipe[1]);
        } else if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
        }
        if (devnull >= 0) {
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > 2) ::close(devnull);
        }

        std::vector<char*> argv;
        argv.reserve(args.size() + 2);
        argv.push_back(const_cast<char*>(prog));
        for (const auto& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        ::execvp(prog, argv.data());
        ::_exit(127);
    }

    if (out_pipe[1] >= 0) ::close(out_pipe[1]);
    if (in_pipe[0] >= 0) ::close(in_pipe[0]);

    if (stdin_data) {
        size_t off = 0;
        while (off < stdin_data->size()) {
            ssize_t w = ::write(in_pipe[1], stdin_data->data() + off, stdin_data->size() - off);
            if (w <= 0) break;
            off += static_cast<size_t>(w);
        }
        ::close(in_pipe[1]);
    }

    if (out_stdout) {
        out_stdout->clear();
        char buf[4096];
        constexpr size_t kMaxClipBytes = 256 * 1024;
        while (out_stdout->size() < kMaxClipBytes) {
            ssize_t r = ::read(out_pipe[0], buf, sizeof(buf));
            if (r <= 0) break;
            out_stdout->append(buf, static_cast<size_t>(r));
        }
        ::close(out_pipe[0]);
    }

    int st = 0;
    ::waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

// ============================================================================
// Read-only Wayland wl_output v4 + zxdg_output_manager_v1 v3 enumeration
// (never pops up portal dialogs; resolves fractional 125%/150% logical bounds)
// ============================================================================
const wl_interface* kXdgOutNullTypes[2] = {nullptr, nullptr};

const wl_message kZxdgOutputRequests[1] = {
    {"destroy", "", kXdgOutNullTypes},
};

const wl_message kZxdgOutputEvents[5] = {
    {"logical_position", "ii", kXdgOutNullTypes},
    {"logical_size", "ii", kXdgOutNullTypes},
    {"done", "", kXdgOutNullTypes},
    {"name", "2s", kXdgOutNullTypes},
    {"description", "2s", kXdgOutNullTypes},
};

const wl_interface kZxdgOutputInterface = {
    "zxdg_output_v1", 3,
    1, kZxdgOutputRequests,
    5, kZxdgOutputEvents,
};

const wl_interface* kGetXdgOutputTypes[2] = {
    &kZxdgOutputInterface, &wl_output_interface
};

const wl_message kZxdgOutputMgrRequests[2] = {
    {"destroy", "", kXdgOutNullTypes},
    {"get_xdg_output", "no", kGetXdgOutputTypes},
};

const wl_interface kZxdgOutputMgrInterface = {
    "zxdg_output_manager_v1", 3,
    2, kZxdgOutputMgrRequests,
    0, nullptr,
};

struct ZxdgOutputV1Listener {
    void (*logical_position)(void* data, wl_proxy* xdg_output, int32_t x, int32_t y);
    void (*logical_size)(void* data, wl_proxy* xdg_output, int32_t width, int32_t height);
    void (*done)(void* data, wl_proxy* xdg_output);
    void (*name)(void* data, wl_proxy* xdg_output, const char* name);
    void (*description)(void* data, wl_proxy* xdg_output, const char* description);
};

struct WlOutputProbe {
    wl_output* proxy = nullptr;
    wl_proxy* xdg_proxy = nullptr;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool has_logical_pos = false;
    bool has_logical_size = false;
    int32_t logical_x = 0;
    int32_t logical_y = 0;
    uint32_t logical_w = 0;
    uint32_t logical_h = 0;
    uint16_t refresh_hz = 60;
    int32_t scale = 1;
    std::string name;
    std::string description;
};

struct WlProbeState {
    wl_registry* reg = nullptr;
    wl_proxy* xdg_mgr = nullptr;
    uint32_t xdg_mgr_name = 0;
    uint32_t xdg_mgr_ver = 0;
    std::vector<std::unique_ptr<WlOutputProbe>> outputs;
};

void wl_out_geometry(void* data, wl_output*, int32_t x, int32_t y, int32_t, int32_t,
                     int32_t, const char*, const char*, int32_t) {
    auto* o = static_cast<WlOutputProbe*>(data);
    o->x = x;
    o->y = y;
}

void wl_out_mode(void* data, wl_output*, uint32_t flags, int32_t w, int32_t h, int32_t refresh_mhz) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if ((flags & WL_OUTPUT_MODE_CURRENT) || o->width == 0) {
        if (w > 0) o->width = static_cast<uint32_t>(w);
        if (h > 0) o->height = static_cast<uint32_t>(h);
        if (refresh_mhz > 0) {
            o->refresh_hz = static_cast<uint16_t>(std::clamp((refresh_mhz + 500) / 1000, 15, 240));
        }
    }
}

void wl_out_done(void*, wl_output*) {}

void wl_out_scale(void* data, wl_output*, int32_t factor) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if (factor > 0) o->scale = factor;
}

void wl_out_name(void* data, wl_output*, const char* name) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if (name && *name) o->name = name;
}

void wl_out_description(void* data, wl_output*, const char* desc) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if (desc && *desc) {
        o->description = desc;
        if (o->name.empty()) o->name = desc;
    }
}

const wl_output_listener kWlOutputListener = {
    wl_out_geometry,
    wl_out_mode,
    wl_out_done,
    wl_out_scale,
    wl_out_name,
    wl_out_description,
};

void xdg_out_logical_position(void* data, wl_proxy*, int32_t x, int32_t y) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if (!o) return;
    o->logical_x = x;
    o->logical_y = y;
    o->has_logical_pos = true;
}

void xdg_out_logical_size(void* data, wl_proxy*, int32_t w, int32_t h) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if (!o || w <= 0 || h <= 0) return;
    o->logical_w = static_cast<uint32_t>(w);
    o->logical_h = static_cast<uint32_t>(h);
    o->has_logical_size = true;
}

void xdg_out_done(void*, wl_proxy*) {}

void xdg_out_name(void* data, wl_proxy*, const char* name) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if (o && name && *name) o->name = name;
}

void xdg_out_description(void* data, wl_proxy*, const char* desc) {
    auto* o = static_cast<WlOutputProbe*>(data);
    if (o && desc && *desc) {
        o->description = desc;
        if (o->name.empty()) o->name = desc;
    }
}

const ZxdgOutputV1Listener kXdgOutputListener = {
    xdg_out_logical_position,
    xdg_out_logical_size,
    xdg_out_done,
    xdg_out_name,
    xdg_out_description,
};

void wl_reg_global(void* data, wl_registry* reg, uint32_t name,
                   const char* iface, uint32_t version) {
    auto* st = static_cast<WlProbeState*>(data);
    if (std::strcmp(iface, wl_output_interface.name) == 0) {
        uint32_t bind_ver = std::min<uint32_t>(version, 4u);
        auto* proxy = static_cast<wl_output*>(
            wl_registry_bind(reg, name, &wl_output_interface, bind_ver));
        if (proxy) {
            auto item = std::make_unique<WlOutputProbe>();
            item->proxy = proxy;
            wl_output_add_listener(proxy, &kWlOutputListener, item.get());
            st->outputs.push_back(std::move(item));
        }
    } else if (std::strcmp(iface, kZxdgOutputMgrInterface.name) == 0 && st->xdg_mgr_name == 0) {
        st->xdg_mgr_name = name;
        st->xdg_mgr_ver = std::min<uint32_t>(version, 3u);
    }
}

void wl_reg_global_remove(void*, wl_registry*, uint32_t) {}

const wl_registry_listener kWlRegistryListener = {
    wl_reg_global,
    wl_reg_global_remove,
};

std::vector<RemoteDisplayInfo> probe_wayland_outputs() {
    auto details = probe_wayland_output_details();
    std::vector<RemoteDisplayInfo> out;
    out.reserve(details.size());
    uint16_t idx = 0;
    for (const auto& d : details) {
        RemoteDisplayInfo info;
        info.index = idx++;
        info.x = d.x;
        info.y = d.y;
        uint32_t eff_w = d.logical_w ? d.logical_w : d.physical_w;
        uint32_t eff_h = d.logical_h ? d.logical_h : d.physical_h;
        info.width = static_cast<uint16_t>(std::min<uint32_t>(eff_w, 65535u));
        info.height = static_cast<uint16_t>(std::min<uint32_t>(eff_h, 65535u));
        info.refresh_hz = d.refresh_hz ? d.refresh_hz : 60;
        info.is_primary = (info.index == 0) ? 1 : 0;
        info.name = d.name.empty() ? ("Wayland-" + std::to_string(info.index + 1)) : d.name;
        out.push_back(std::move(info));
    }
    return out;
}

// PipeWire C callbacks trampolined into WaylandScreenCapture
void pw_on_state_changed(void* userdata, pw_stream_state old_st,
                         pw_stream_state new_st, const char* error) {
    auto* self = static_cast<WaylandScreenCapture*>(userdata);
    if (self) self->on_pw_state_changed(static_cast<int>(old_st), static_cast<int>(new_st), error);
}

void pw_on_param_changed(void* userdata, uint32_t id, const spa_pod* param) {
    auto* self = static_cast<WaylandScreenCapture*>(userdata);
    if (self) self->on_pw_param_changed(id, param);
}

void pw_on_process(void* userdata) {
    auto* self = static_cast<WaylandScreenCapture*>(userdata);
    if (self) self->on_pw_process();
}

const spa_pod* build_format_pod_ex(spa_pod_builder* b,
                                   bool with_dmabuf_modifiers,
                                   bool fixate_modifier,
                                   uint64_t fixated_modifier,
                                   const std::vector<uint64_t>* offered_mods) {
    spa_pod_frame obj_f{};
    spa_pod_builder_push_object(b, &obj_f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(b,
                        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                        0);

    // Accepted pixel formats: BGRx preferred (zero copy), BGRA, RGBx, RGBA
    spa_pod_frame fmt_f{};
    spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_format, 0);
    spa_pod_builder_push_choice(b, &fmt_f, SPA_CHOICE_Enum, 0);
    spa_pod_builder_id(b, SPA_VIDEO_FORMAT_BGRx);
    spa_pod_builder_id(b, SPA_VIDEO_FORMAT_BGRx);
    spa_pod_builder_id(b, SPA_VIDEO_FORMAT_BGRA);
    spa_pod_builder_id(b, SPA_VIDEO_FORMAT_RGBx);
    spa_pod_builder_id(b, SPA_VIDEO_FORMAT_RGBA);
    spa_pod_builder_pop(b, &fmt_f);

    if (with_dmabuf_modifiers) {
        if (fixate_modifier) {
            spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
            spa_pod_builder_long(b, static_cast<int64_t>(fixated_modifier));
        } else {
            spa_pod_frame mod_f{};
            spa_pod_builder_prop(
                b, SPA_FORMAT_VIDEO_modifier,
                SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
            spa_pod_builder_push_choice(b, &mod_f, SPA_CHOICE_Enum, 0);
            std::vector<uint64_t> mods;
            if (offered_mods && !offered_mods->empty()) {
                mods = *offered_mods;
            } else {
                mods = query_vulkan_drm_modifiers(0);
                // Always include LINEAR (0) first and INVALID as last-resort implicit modifier
                if (std::find(mods.begin(), mods.end(), 0ULL) == mods.end()) {
                    mods.insert(mods.begin(), 0ULL);
                }
                mods.push_back(0x00FFFFFFFFFFFFFFULL);
            }
            spa_pod_builder_long(b, static_cast<int64_t>(mods.front()));
            for (uint64_t m : mods) {
                spa_pod_builder_long(b, static_cast<int64_t>(m));
            }
            spa_pod_builder_pop(b, &mod_f);
        }
    }

    // Resolution range
    spa_pod_frame size_f{};
    spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_size, 0);
    spa_pod_builder_push_choice(b, &size_f, SPA_CHOICE_Range, 0);
    spa_rectangle def_sz{1920, 1080};
    spa_rectangle min_sz{64, 64};
    spa_rectangle max_sz{7680, 4320};
    spa_pod_builder_rectangle(b, def_sz.width, def_sz.height);
    spa_pod_builder_rectangle(b, min_sz.width, min_sz.height);
    spa_pod_builder_rectangle(b, max_sz.width, max_sz.height);
    spa_pod_builder_pop(b, &size_f);

    // Framerate range (variable 0..240 fps + maxFramerate 120 fps for compositor pacing)
    spa_pod_frame fps_f{};
    spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_framerate, 0);
    spa_pod_builder_push_choice(b, &fps_f, SPA_CHOICE_Range, 0);
    spa_pod_builder_fraction(b, 0, 1);
    spa_pod_builder_fraction(b, 0, 1);
    spa_pod_builder_fraction(b, 240, 1);
    spa_pod_builder_pop(b, &fps_f);

    spa_pod_frame maxfps_f{};
    spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_maxFramerate, 0);
    spa_pod_builder_push_choice(b, &maxfps_f, SPA_CHOICE_Range, 0);
    spa_pod_builder_fraction(b, 120, 1);
    spa_pod_builder_fraction(b, 1, 1);
    spa_pod_builder_fraction(b, 240, 1);
    spa_pod_builder_pop(b, &maxfps_f);

    return static_cast<const spa_pod*>(spa_pod_builder_pop(b, &obj_f));
}

std::vector<uint64_t> extract_offered_modifiers(const spa_pod_prop* mod_prop) {
    std::vector<uint64_t> out;
    if (!mod_prop) return out;
    if (spa_pod_is_choice(&mod_prop->value)) {
        uint32_t n_vals = 0, choice = 0;
        const spa_pod* child = spa_pod_get_values(&mod_prop->value, &n_vals, &choice);
        if (child && child->type == SPA_TYPE_Long && n_vals > 0) {
            const int64_t* vals = static_cast<const int64_t*>(SPA_POD_CONTENTS(struct spa_pod_choice, &mod_prop->value));
            for (uint32_t i = 0; i < n_vals; ++i) {
                uint64_t m = static_cast<uint64_t>(vals[i]);
                if (std::find(out.begin(), out.end(), m) == out.end()) out.push_back(m);
            }
        }
    } else {
        int64_t v = 0;
        if (spa_pod_get_long(&mod_prop->value, &v) >= 0) {
            out.push_back(static_cast<uint64_t>(v));
        }
    }
    return out;
}

} // namespace

std::vector<WaylandOutputInfo> probe_wayland_output_details() {
    std::vector<WaylandOutputInfo> out;
    wl_display* dpy = wl_display_connect(nullptr);
    if (!dpy) return out;

    WlProbeState state;
    wl_registry* reg = wl_display_get_registry(dpy);
    state.reg = reg;
    if (reg) {
        wl_registry_add_listener(reg, &kWlRegistryListener, &state);
        wl_display_roundtrip(dpy); // enumerate globals & bind wl_output

        if (state.xdg_mgr_name != 0 && state.xdg_mgr_ver != 0) {
            state.xdg_mgr = static_cast<wl_proxy*>(
                wl_registry_bind(reg, state.xdg_mgr_name, &kZxdgOutputMgrInterface, state.xdg_mgr_ver));
            if (state.xdg_mgr) {
                for (auto& item : state.outputs) {
                    if (!item->proxy) continue;
                    item->xdg_proxy = wl_proxy_marshal_flags(
                        state.xdg_mgr, 1 /* get_xdg_output */, &kZxdgOutputInterface,
                        state.xdg_mgr_ver, 0, nullptr, item->proxy);
                    if (item->xdg_proxy) {
                        wl_proxy_add_listener(
                            item->xdg_proxy,
                            reinterpret_cast<void (**)(void)>(const_cast<ZxdgOutputV1Listener*>(&kXdgOutputListener)),
                            item.get());
                    }
                }
            }
        }
        wl_display_roundtrip(dpy); // flush wl_output & zxdg_output_v1 events
    }

    for (auto& item : state.outputs) {
        uint32_t eff_w = item->has_logical_size ? item->logical_w : item->width;
        uint32_t eff_h = item->has_logical_size ? item->logical_h : item->height;
        if (eff_w > 0 && eff_h > 0) {
            WaylandOutputInfo info;
            info.name = item->name;
            info.description = item->description;
            info.x = item->has_logical_pos ? item->logical_x : item->x;
            info.y = item->has_logical_pos ? item->logical_y : item->y;
            info.logical_w = eff_w;
            info.logical_h = eff_h;
            info.physical_w = item->width ? item->width : eff_w;
            info.physical_h = item->height ? item->height : eff_h;
            info.refresh_hz = item->refresh_hz ? item->refresh_hz : 60;
            if (info.logical_w > 0 && info.physical_w > 0) {
                info.scale_pct = static_cast<uint32_t>(
                    std::lround(100.0 * static_cast<double>(info.physical_w) / static_cast<double>(info.logical_w)));
                if (info.scale_pct < 50) info.scale_pct = static_cast<uint32_t>(item->scale) * 100u;
            } else {
                info.scale_pct = static_cast<uint32_t>(std::max<int32_t>(1, item->scale)) * 100u;
            }
            out.push_back(std::move(info));
        }
        if (item->xdg_proxy) {
            wl_proxy_marshal_flags(item->xdg_proxy, 0 /* destroy */, nullptr,
                                   wl_proxy_get_version(item->xdg_proxy), WL_MARSHAL_FLAG_DESTROY);
            item->xdg_proxy = nullptr;
        }
        if (item->proxy) {
            wl_output_destroy(item->proxy);
            item->proxy = nullptr;
        }
    }
    if (state.xdg_mgr) {
        wl_proxy_marshal_flags(state.xdg_mgr, 0 /* destroy */, nullptr,
                               wl_proxy_get_version(state.xdg_mgr), WL_MARSHAL_FLAG_DESTROY);
        state.xdg_mgr = nullptr;
    }
    if (reg) wl_registry_destroy(reg);
    wl_display_disconnect(dpy);
    return out;
}

void convert_wayland_row_to_bgra(const uint8_t* src, uint8_t* dst,
                                 uint32_t width, uint32_t spa_video_format) {
    if (!src || !dst || width == 0) return;
    if (spa_video_format == SPA_VIDEO_FORMAT_BGRA) {
        std::memcpy(dst, src, static_cast<size_t>(width) * 4);
        return;
    }
    if (spa_video_format == SPA_VIDEO_FORMAT_BGRx) {
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t px = 0;
            std::memcpy(&px, src + static_cast<size_t>(x) * 4, 4);
            px |= 0xFF000000u;
            std::memcpy(dst + static_cast<size_t>(x) * 4, &px, 4);
        }
        return;
    }
    if (spa_video_format == SPA_VIDEO_FORMAT_RGBx) {
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t px = 0;
            std::memcpy(&px, src + static_cast<size_t>(x) * 4, 4);
            // Little-endian RGBx = [R, G, B, x] -> BGRA = [B, G, R, FF]
            uint32_t out = (px & 0x0000FF00u) | ((px & 0x000000FFu) << 16) |
                           ((px & 0x00FF0000u) >> 16) | 0xFF000000u;
            std::memcpy(dst + static_cast<size_t>(x) * 4, &out, 4);
        }
        return;
    }
    if (spa_video_format == SPA_VIDEO_FORMAT_RGBA) {
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t px = 0;
            std::memcpy(&px, src + static_cast<size_t>(x) * 4, 4);
            uint32_t out = (px & 0xFF00FF00u) | ((px & 0x000000FFu) << 16) |
                           ((px & 0x00FF0000u) >> 16);
            std::memcpy(dst + static_cast<size_t>(x) * 4, &out, 4);
        }
        return;
    }
    std::memcpy(dst, src, static_cast<size_t>(width) * 4);
}

uint32_t spa_format_to_drm_fourcc(uint32_t spa_fmt) {
    switch (spa_fmt) {
        case SPA_VIDEO_FORMAT_BGRx: return drm_fourcc('X', 'R', '2', '4'); // [B,G,R,x] -> DRM_FORMAT_XRGB8888
        case SPA_VIDEO_FORMAT_BGRA: return drm_fourcc('A', 'R', '2', '4'); // [B,G,R,A] -> DRM_FORMAT_ARGB8888
        case SPA_VIDEO_FORMAT_RGBx: return drm_fourcc('X', 'B', '2', '4'); // [R,G,B,x] -> DRM_FORMAT_XBGR8888
        case SPA_VIDEO_FORMAT_RGBA: return drm_fourcc('A', 'B', '2', '4'); // [R,G,B,A] -> DRM_FORMAT_ABGR8888
        default: return 0;
    }
}

// ============================================================================
// WaylandScreenCapture
// ============================================================================
WaylandScreenCapture::WaylandScreenCapture(std::shared_ptr<WaylandPortalSession> portal)
    : portal_(portal ? std::move(portal) : std::make_shared<WaylandPortalSession>()) {}

WaylandScreenCapture::~WaylandScreenCapture() {
    restore_resolution_internal(false);
    stop_pipewire();
    if (xwayland_dpy_) {
        XCloseDisplay(static_cast<Display*>(xwayland_dpy_));
        xwayland_dpy_ = nullptr;
    }
    if (portal_) portal_->close();
}

std::vector<RemoteDisplayInfo> WaylandScreenCapture::list_displays() {
    if (probed_output_names_.empty()) {
        auto initial = probe_wayland_outputs();
        for (const auto& d : initial) {
            probed_output_names_.push_back(d.name);
        }
    }

    // 1. If PipeWire stream has active negotiated dimensions, return authoritative portal stream(s)
    {
        std::lock_guard<std::mutex> lk(frame_mu_);
        uint32_t live_w = frame_w_ ? frame_w_ : neg_w_;
        uint32_t live_h = frame_h_ ? frame_h_ : neg_h_;
        if (live_w > 0 && live_h > 0 && portal_ && portal_->is_active()) {
            auto pstreams = portal_->streams();
            std::vector<RemoteDisplayInfo> out;
            uint16_t idx = 0;
            for (const auto& ps : pstreams) {
                RemoteDisplayInfo d;
                d.index = idx;
                d.x = ps.x;
                d.y = ps.y;
                d.width = static_cast<uint16_t>((idx == selected_index_ || !ps.width) ? live_w : ps.width);
                d.height = static_cast<uint16_t>((idx == selected_index_ || !ps.height) ? live_h : ps.height);
                d.refresh_hz = 60;
                d.is_primary = (idx == 0) ? 1 : 0;
                if (idx < probed_output_names_.size() && !probed_output_names_[idx].empty()) {
                    d.name = probed_output_names_[idx];
                } else {
                    d.name = (ps.source_type == 4 ? "Virtual-" : "Wayland-") + std::to_string(idx + 1);
                }
                ++idx;
                out.push_back(std::move(d));
            }
            if (!out.empty()) return out;
        }
    }

    // 2. Otherwise read-only Wayland wl_output probe (zero portal popups)
    auto probed = probe_wayland_outputs();
    if (!probed.empty()) {
        probed_output_names_.clear();
        for (const auto& d : probed) {
            probed_output_names_.push_back(d.name);
        }
        return probed;
    }

    RemoteDisplayInfo fallback;
    fallback.index = 0;
    fallback.x = 0;
    fallback.y = 0;
    fallback.width = 1920;
    fallback.height = 1080;
    fallback.refresh_hz = 60;
    fallback.is_primary = 1;
    fallback.name = "Wayland Display";
    return {fallback};
}

bool WaylandScreenCapture::select_display(uint16_t index) {
    uint32_t new_node = 0;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        selected_index_ = index;
        if (portal_) {
            portal_->set_selected_stream_index(index);
        }
        if (portal_ && portal_->is_active()) {
            auto ps = portal_->active_stream(index);
            new_node = ps.node_id;
            if (new_node == target_node_id_) return true;
        } else {
            return true;
        }
    }
    if (new_node != 0) {
        stop_pipewire();
        std::lock_guard<std::mutex> lk(state_mu_);
        target_node_id_ = new_node;
    }
    return true;
}

void WaylandScreenCapture::end_session() {
    std::lock_guard<std::mutex> lk(state_mu_);
    cursor_hidden_sent_ = false;
    zero_copy_consumer_.store(false, std::memory_order_relaxed);
    if (pw_loop_ && pw_stream_ && !paused_) {
        pw_thread_loop_lock(pw_loop_);
        pw_stream_set_active(pw_stream_, false);
        pw_thread_loop_unlock(pw_loop_);
        paused_ = true;
    }
}

void WaylandScreenCapture::set_zero_copy_consumer(bool enabled) {
    zero_copy_consumer_.store(enabled, std::memory_order_release);
}

void WaylandScreenCapture::stop_pipewire() {
    pw_thread_loop* loop = nullptr;
    pw_stream* stream = nullptr;
    pw_core* core = nullptr;
    pw_context* ctx = nullptr;
    pw_stream_events* ev = nullptr;
    spa_hook* hook = nullptr;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        loop = pw_loop_;
        // Lock the PipeWire loop BEFORE clearing pw_stream_ so any in-flight callback
        // completes cleanly with valid pointers instead of racing on a null pw_stream_.
        if (loop) {
            pw_thread_loop_lock(loop);
        }
        stream = pw_stream_;
        core = pw_core_;
        ctx = pw_ctx_;
        ev = pw_events_;
        hook = pw_hook_;
        pw_loop_ = nullptr;
        pw_stream_ = nullptr;
        pw_core_ = nullptr;
        pw_ctx_ = nullptr;
        pw_events_ = nullptr;
        pw_hook_ = nullptr;
        paused_ = false;
    }

    if (loop) {
        if (hook) {
            spa_hook_remove(hook);
        }
        if (stream) {
            pw_stream_destroy(stream);
        }
        if (core) {
            pw_core_disconnect(core);
        }
        if (ctx) {
            pw_context_destroy(ctx);
        }
        pw_thread_loop_unlock(loop);
        pw_thread_loop_stop(loop);
        pw_thread_loop_destroy(loop);
    }
    delete hook;
    delete ev;
    {
        std::lock_guard<std::mutex> lk(frame_mu_);
        if (ready_dmabuf_fd_ >= 0) {
            ::close(ready_dmabuf_fd_);
            ready_dmabuf_fd_ = -1;
        }
        if (deliver_dmabuf_fd_ >= 0) {
            ::close(deliver_dmabuf_fd_);
            deliver_dmabuf_fd_ = -1;
        }
    }
    stream_ready_ = false;
    stream_broken_ = false;
}

bool WaylandScreenCapture::ensure_pipewire_started() {
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (pw_stream_ && !stream_broken_.load()) {
            if (paused_ && pw_loop_) {
                pw_thread_loop_lock(pw_loop_);
                pw_stream_set_active(pw_stream_, true);
                pw_thread_loop_unlock(pw_loop_);
                paused_ = false;
            }
            return true;
        }
    }

    if (stream_broken_.load()) {
        stop_pipewire();
        if (portal_ && !portal_->has_portal_pointer()) {
            portal_->close();
        }
    }

    if (!portal_ || !portal_->ensure_started(false)) {
        if (portal_ && !portal_->last_error().empty()) {
            std::cerr << "[WaylandCapture] Portal session failed: "
                      << portal_->last_error() << std::endl;
        }
        return false;
    }

    int fd = portal_->dup_pipewire_fd();
    if (fd < 0) return false;

    uint16_t sel_idx = 0;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        sel_idx = selected_index_;
    }
    auto pstream = portal_->active_stream(sel_idx);
    if (pstream.node_id == 0) {
        ::close(fd);
        return false;
    }

    ensure_pw_init();

    pw_thread_loop* loop = pw_thread_loop_new("ragudesk-pw", nullptr);
    if (!loop) {
        ::close(fd);
        return false;
    }
    pw_context* ctx = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
    if (!ctx) {
        pw_thread_loop_destroy(loop);
        ::close(fd);
        return false;
    }

    pw_thread_loop_lock(loop);
    if (pw_thread_loop_start(loop) < 0) {
        pw_context_destroy(ctx);
        pw_thread_loop_unlock(loop);
        pw_thread_loop_destroy(loop);
        ::close(fd);
        return false;
    }

    pw_core* core = pw_context_connect_fd(ctx, fd, nullptr, 0);
    if (!core) {
        pw_context_destroy(ctx);
        pw_thread_loop_unlock(loop);
        pw_thread_loop_stop(loop);
        pw_thread_loop_destroy(loop);
        return false;
    }

    auto* ev = new pw_stream_events{};
    ev->version = PW_VERSION_STREAM_EVENTS;
    ev->state_changed = pw_on_state_changed;
    ev->param_changed = pw_on_param_changed;
    ev->process = pw_on_process;
    auto* hook = new spa_hook{};

    pw_properties* props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        nullptr);

    pw_stream* stream = pw_stream_new(core, "ragudesk-screencast", props);
    if (!stream) {
        delete hook;
        delete ev;
        pw_core_disconnect(core);
        pw_context_destroy(ctx);
        pw_thread_loop_unlock(loop);
        pw_thread_loop_stop(loop);
        pw_thread_loop_destroy(loop);
        return false;
    }

    pw_stream_add_listener(stream, hook, ev, this);

    {
        std::lock_guard<std::mutex> lk(state_mu_);
        pw_loop_ = loop;
        pw_ctx_ = ctx;
        pw_core_ = core;
        pw_stream_ = stream;
        pw_events_ = ev;
        pw_hook_ = hook;
        target_node_id_ = pstream.node_id;
        paused_ = false;
        stream_broken_ = false;
    }

    uint8_t pod_buf[2048];
    spa_pod_builder b{};
    spa_pod_builder_init(&b, pod_buf, sizeof(pod_buf));
    const spa_pod* params[2] = {
        build_format_pod_ex(&b, true, false, 0, nullptr),
        build_format_pod_ex(&b, false, false, 0, nullptr),
    };

    pw_stream_flags flags = PW_STREAM_FLAG_AUTOCONNECT;
    int rc = pw_stream_connect(stream, PW_DIRECTION_INPUT, pstream.node_id, flags, params, 2);
    if (rc < 0) {
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            pw_loop_ = nullptr;
            pw_ctx_ = nullptr;
            pw_core_ = nullptr;
            pw_stream_ = nullptr;
            pw_events_ = nullptr;
            pw_hook_ = nullptr;
        }
        spa_hook_remove(hook);
        pw_stream_destroy(stream);
        delete hook;
        delete ev;
        pw_core_disconnect(core);
        pw_context_destroy(ctx);
        pw_thread_loop_unlock(loop);
        pw_thread_loop_stop(loop);
        pw_thread_loop_destroy(loop);
        return false;
    }

    pw_thread_loop_unlock(loop);
    return true;
}

void WaylandScreenCapture::on_pw_state_changed(int, int new_state, const char* error) {
    auto st = static_cast<pw_stream_state>(new_state);
    if (st == PW_STREAM_STATE_STREAMING) {
        stream_ready_ = true;
    } else if (st == PW_STREAM_STATE_ERROR ||
               (st == PW_STREAM_STATE_UNCONNECTED && stream_ready_.load())) {
        if (st == PW_STREAM_STATE_ERROR) {
            std::cerr << "[WaylandCapture] PipeWire stream error: "
                      << (error ? error : "unknown") << std::endl;
        }
        stream_broken_ = true;
        frame_cv_.notify_all();
    }
}

void WaylandScreenCapture::on_pw_param_changed(uint32_t id, const spa_pod* param) {
    if (!param || id != SPA_PARAM_Format) return;
    spa_video_info_raw info{};
    if (spa_format_video_raw_parse(param, &info) < 0) return;

    pw_stream* stream = pw_stream_;
    const spa_pod_prop* mod_prop = spa_pod_find_prop(param, nullptr, SPA_FORMAT_VIDEO_modifier);
    if (mod_prop && (mod_prop->flags & SPA_POD_PROP_FLAG_DONT_FIXATE) != 0 && stream) {
        std::vector<uint64_t> offered = extract_offered_modifiers(mod_prop);
        std::vector<uint64_t> vk_mods = query_vulkan_drm_modifiers(0);
        uint64_t chosen = 0x00FFFFFFFFFFFFFFULL;
        if (std::find(offered.begin(), offered.end(), 0ULL) != offered.end()) {
            chosen = 0ULL; // DRM_FORMAT_MOD_LINEAR is always safest single-plane modifier
        } else {
            for (uint64_t vm : vk_mods) {
                if (std::find(offered.begin(), offered.end(), vm) != offered.end()) {
                    chosen = vm;
                    break;
                }
            }
            if (chosen == 0x00FFFFFFFFFFFFFFULL && !offered.empty()) {
                chosen = offered.front();
            }
        }
        uint8_t fbuf[2048];
        spa_pod_builder fb{};
        spa_pod_builder_init(&fb, fbuf, sizeof(fbuf));
        const spa_pod* fix_params[2] = {
            build_format_pod_ex(&fb, true, true, chosen, nullptr),
            build_format_pod_ex(&fb, false, false, 0, nullptr),
        };
        pw_stream_update_params(stream, fix_params, 2);
        return;
    }

    bool has_dmabuf = (mod_prop != nullptr);
    dmabuf_negotiated_.store(has_dmabuf, std::memory_order_release);

    if (info.size.width > 0 && info.size.height > 0) {
        std::lock_guard<std::mutex> lk(frame_mu_);
        bool size_changed = (neg_w_ != info.size.width || neg_h_ != info.size.height);
        neg_format_ = static_cast<uint32_t>(info.format);
        neg_drm_modifier_ = has_dmabuf ? info.modifier : 0x00FFFFFFFFFFFFFFULL;
        neg_w_ = info.size.width;
        neg_h_ = info.size.height;
        if (size_changed || frame_w_ == 0 || frame_h_ == 0) {
            frame_w_ = neg_w_;
            frame_h_ = neg_h_;
            if (size_changed) {
                has_fresh_frame_ = false;
                frame_cv_.notify_all();
            }
        }
    }

    if (stream && info.size.width > 0 && info.size.height > 0) {
        uint8_t buf[768];
        spa_pod_builder b{};
        spa_pod_builder_init(&b, buf, sizeof(buf));

        const int32_t min_stride = static_cast<int32_t>(info.size.width * 4u);
        const int32_t max_stride =
            has_dmabuf ? std::max<int32_t>(min_stride * 2, min_stride + 4096) : (min_stride + 4096);
        const int32_t min_size = static_cast<int32_t>(
            std::min<int64_t>(INT32_MAX, static_cast<int64_t>(min_stride) * info.size.height));
        const int32_t max_size = static_cast<int32_t>(std::min<int64_t>(
            INT32_MAX, static_cast<int64_t>(max_stride) * info.size.height * (has_dmabuf ? 2 : 1)));

        spa_pod_frame bf{};
        spa_pod_builder_push_object(&b, &bf, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers);
        spa_pod_frame bf_num{};
        spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_buffers, 0);
        spa_pod_builder_push_choice(&b, &bf_num, SPA_CHOICE_Range, 0);
        spa_pod_builder_int(&b, 4);
        spa_pod_builder_int(&b, 2);
        spa_pod_builder_int(&b, 8);
        spa_pod_builder_pop(&b, &bf_num);

        spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_blocks, 0);
        spa_pod_builder_int(&b, 1);

        // Use range choices for size & stride so aligned buffers on GNOME Mutter / KDE KWin negotiate cleanly.
        spa_pod_frame bf_sz{};
        spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_size, 0);
        spa_pod_builder_push_choice(&b, &bf_sz, SPA_CHOICE_Range, 0);
        spa_pod_builder_int(&b, min_size);
        spa_pod_builder_int(&b, min_size);
        spa_pod_builder_int(&b, max_size);
        spa_pod_builder_pop(&b, &bf_sz);

        spa_pod_frame bf_st{};
        spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_stride, 0);
        spa_pod_builder_push_choice(&b, &bf_st, SPA_CHOICE_Range, 0);
        spa_pod_builder_int(&b, min_stride);
        spa_pod_builder_int(&b, min_stride);
        spa_pod_builder_int(&b, max_stride);
        spa_pod_builder_pop(&b, &bf_st);

        spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_align, 0);
        spa_pod_builder_int(&b, 16);

        spa_pod_frame bf_dt{};
        spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_dataType, 0);
        spa_pod_builder_push_choice(&b, &bf_dt, SPA_CHOICE_Flags, 0);
        int32_t dtype_mask = has_dmabuf
                                 ? ((1 << SPA_DATA_DmaBuf) | (1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr))
                                 : ((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr));
        spa_pod_builder_int(&b, dtype_mask);
        spa_pod_builder_pop(&b, &bf_dt);
        const spa_pod* p_buffers = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &bf));

        spa_pod_frame mf{};
        spa_pod_builder_push_object(&b, &mf, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
        spa_pod_builder_prop(&b, SPA_PARAM_META_type, 0);
        spa_pod_builder_id(&b, SPA_META_VideoCrop);
        spa_pod_builder_prop(&b, SPA_PARAM_META_size, 0);
        spa_pod_builder_int(&b, static_cast<int32_t>(sizeof(spa_meta_region)));
        const spa_pod* p_meta = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &mf));

        const spa_pod* params[2] = {p_buffers, p_meta};
        pw_stream_update_params(stream, params, 2);
    }
}

void WaylandScreenCapture::on_pw_process() {
    pw_stream* stream = pw_stream_;
    if (!stream) return;

    // Drain any queued buffers down to the newest one to prevent queue latency
    pw_buffer* newest = nullptr;
    while (pw_buffer* b = pw_stream_dequeue_buffer(stream)) {
        if (newest) {
            pw_stream_queue_buffer(stream, newest);
        }
        newest = b;
    }
    if (!newest) return;

    spa_buffer* sbuf = newest->buffer;
    if (!sbuf || sbuf->n_datas == 0) {
        pw_stream_queue_buffer(stream, newest);
        return;
    }

    spa_data* d = &sbuf->datas[0];
    uint32_t full_w = 0, full_h = 0, fmt = 0;
    {
        std::lock_guard<std::mutex> lk(frame_mu_);
        full_w = neg_w_;
        full_h = neg_h_;
        fmt = neg_format_;
    }

    uint32_t crop_x = 0, crop_y = 0, crop_w = full_w, crop_h = full_h;
    if (full_w > 0 && full_h > 0) {
        if (auto* crop = static_cast<spa_meta_region*>(
                spa_buffer_find_meta_data(sbuf, SPA_META_VideoCrop, sizeof(spa_meta_region)))) {
            if (crop->region.size.width > 0 && crop->region.size.height > 0 &&
                crop->region.position.x >= 0 && crop->region.position.y >= 0 &&
                static_cast<uint32_t>(crop->region.position.x) + crop->region.size.width <= full_w &&
                static_cast<uint32_t>(crop->region.position.y) + crop->region.size.height <= full_h) {
                crop_x = static_cast<uint32_t>(crop->region.position.x);
                crop_y = static_cast<uint32_t>(crop->region.position.y);
                crop_w = crop->region.size.width;
                crop_h = crop->region.size.height;
            }
        }
    }

    uint32_t stride = (d->chunk && d->chunk->stride > 0)
                          ? static_cast<uint32_t>(d->chunk->stride)
                          : (full_w * 4);
    uint32_t next_drm_fmt = spa_format_to_drm_fourcc(fmt);
    bool dmabuf_uncropped = (d->type == SPA_DATA_DmaBuf && d->fd >= 0 &&
                             next_drm_fmt != 0 && full_w > 0 && full_h > 0 &&
                             stride >= full_w * 4 &&
                             crop_x == 0 && crop_y == 0 && crop_w == full_w && crop_h == full_h);

    size_t dmabuf_bytes = d->maxsize;
    if (d->type == SPA_DATA_DmaBuf && d->fd >= 0 && full_w > 0 && full_h > 0) {
        const size_t min_bytes =
            static_cast<size_t>(stride) * full_h + (d->chunk ? d->chunk->offset : 0u);
        if (dmabuf_bytes < min_bytes) {
            off_t sz = ::lseek(static_cast<int>(d->fd), 0, SEEK_END);
            if (sz > 0) {
                dmabuf_bytes = static_cast<size_t>(sz);
                ::lseek(static_cast<int>(d->fd), 0, SEEK_SET);
            }
        }
        if (dmabuf_bytes < min_bytes) {
            dmabuf_bytes = min_bytes;
        }
    }
    const uint32_t clamped_dmabuf_size =
        static_cast<uint32_t>(std::min<size_t>(dmabuf_bytes, UINT32_MAX));

    // Pure GPU zero-copy fast path: skip mmap(), DMA_BUF_IOCTL_SYNC, and CPU pixel conversion completely.
    if (dmabuf_uncropped && zero_copy_consumer_.load(std::memory_order_acquire)) {
        int next_dmabuf_fd = ::fcntl(static_cast<int>(d->fd), F_DUPFD_CLOEXEC, 3);
        if (next_dmabuf_fd >= 0) {
            std::lock_guard<std::mutex> lk(frame_mu_);
            ready_bgra_.clear();
            if (ready_dmabuf_fd_ >= 0) ::close(ready_dmabuf_fd_);
            ready_dmabuf_fd_ = next_dmabuf_fd;
            ready_drm_format_ = next_drm_fmt;
            ready_drm_modifier_ = neg_drm_modifier_;
            ready_dmabuf_offset_ = d->chunk ? d->chunk->offset : 0;
            ready_dmabuf_stride_ = stride;
            ready_dmabuf_size_ = clamped_dmabuf_size;
            frame_w_ = full_w;
            frame_h_ = full_h;
            has_frame_ = true;
            has_fresh_frame_ = true;
            ++frame_seq_;
            frame_cv_.notify_one();
            pw_stream_queue_buffer(stream, newest);
            return;
        }
    }

    uint8_t* mapped_ptr = nullptr;
    size_t mapped_len = 0;
    bool did_mmap = false;
    bool did_dmabuf_sync = false;

    const uint8_t* src_base = static_cast<const uint8_t*>(d->data);
    const size_t map_bytes = (d->type == SPA_DATA_DmaBuf) ? dmabuf_bytes : d->maxsize;
    if (!src_base && (d->type == SPA_DATA_DmaBuf || d->type == SPA_DATA_MemFd) &&
        d->fd >= 0 && map_bytes > 0) {
        void* p = ::mmap(nullptr, map_bytes, PROT_READ, MAP_SHARED, static_cast<int>(d->fd), 0);
        if (p != MAP_FAILED) {
            mapped_ptr = static_cast<uint8_t*>(p);
            mapped_len = map_bytes;
            did_mmap = true;
            if (d->type == SPA_DATA_DmaBuf) {
                dma_buf_sync sync_start{};
                sync_start.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ;
                ::ioctl(static_cast<int>(d->fd), DMA_BUF_IOCTL_SYNC, &sync_start);
                did_dmabuf_sync = true;
            }
            src_base = mapped_ptr;
        }
    }

    bool published = false;
    if (src_base && d->chunk && (d->chunk->size > 0 || d->type == SPA_DATA_DmaBuf)) {
        if (full_w > 0 && full_h > 0 && stride >= full_w * 4) {
            const uint8_t* pixels = src_base + d->chunk->offset;
            size_t avail =
                (d->type == SPA_DATA_DmaBuf)
                    ? (did_mmap ? (mapped_len > d->chunk->offset ? mapped_len - d->chunk->offset : 0)
                                : (dmabuf_bytes > d->chunk->offset ? dmabuf_bytes - d->chunk->offset : 0))
                    : ((d->chunk->size > 0) ? d->chunk->size : static_cast<size_t>(full_h) * stride);
            if (static_cast<size_t>(crop_y + crop_h - 1) * stride +
                    static_cast<size_t>(crop_x + crop_w) * 4 <=
                avail) {
                // Convert outside frame_mu_ into PipeWire-owned write_bgra_
                write_bgra_.resize(static_cast<size_t>(crop_w) * crop_h * 4);
                for (uint32_t y = 0; y < crop_h; ++y) {
                    const uint8_t* row_src = pixels + static_cast<size_t>(crop_y + y) * stride +
                                             static_cast<size_t>(crop_x) * 4;
                    uint8_t* row_dst = write_bgra_.data() + static_cast<size_t>(y) * crop_w * 4;
                    convert_wayland_row_to_bgra(row_src, row_dst, crop_w, fmt);
                }
                // Also attach dup'd DMA-BUF fd on CPU fallback frames so GPU consumer can probe zero-copy
                int next_dmabuf_fd = -1;
                uint32_t next_drm_fmt_out = 0;
                uint64_t next_drm_mod = 0x00FFFFFFFFFFFFFFULL;
                if (dmabuf_uncropped) {
                    next_dmabuf_fd = ::fcntl(static_cast<int>(d->fd), F_DUPFD_CLOEXEC, 3);
                    if (next_dmabuf_fd >= 0) {
                        next_drm_fmt_out = next_drm_fmt;
                        next_drm_mod = neg_drm_modifier_;
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(frame_mu_);
                    write_bgra_.swap(ready_bgra_);
                    if (ready_dmabuf_fd_ >= 0) ::close(ready_dmabuf_fd_);
                    ready_dmabuf_fd_ = next_dmabuf_fd;
                    ready_drm_format_ = next_drm_fmt_out;
                    ready_drm_modifier_ = next_drm_mod;
                    ready_dmabuf_offset_ = d->chunk->offset;
                    ready_dmabuf_stride_ = stride;
                    ready_dmabuf_size_ = (next_dmabuf_fd >= 0) ? clamped_dmabuf_size : 0;
                    frame_w_ = crop_w;
                    frame_h_ = crop_h;
                    has_frame_ = true;
                    has_fresh_frame_ = true;
                    ++frame_seq_;
                    frame_cv_.notify_one();
                }
                published = true;
            }
        }
    }
    if (!published && dmabuf_uncropped) {
        int next_dmabuf_fd = ::fcntl(static_cast<int>(d->fd), F_DUPFD_CLOEXEC, 3);
        if (next_dmabuf_fd >= 0) {
            std::lock_guard<std::mutex> lk(frame_mu_);
            ready_bgra_.clear();
            if (ready_dmabuf_fd_ >= 0) ::close(ready_dmabuf_fd_);
            ready_dmabuf_fd_ = next_dmabuf_fd;
            ready_drm_format_ = next_drm_fmt;
            ready_drm_modifier_ = neg_drm_modifier_;
            ready_dmabuf_offset_ = d->chunk ? d->chunk->offset : 0;
            ready_dmabuf_stride_ = stride;
            ready_dmabuf_size_ = clamped_dmabuf_size;
            frame_w_ = full_w;
            frame_h_ = full_h;
            has_frame_ = true;
            has_fresh_frame_ = true;
            ++frame_seq_;
            frame_cv_.notify_one();
        }
    }

    if (did_mmap && mapped_ptr) {
        if (did_dmabuf_sync) {
            dma_buf_sync sync_end{};
            sync_end.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
            ::ioctl(static_cast<int>(d->fd), DMA_BUF_IOCTL_SYNC, &sync_end);
        }
        ::munmap(mapped_ptr, mapped_len);
    }

    pw_stream_queue_buffer(stream, newest);
}

bool WaylandScreenCapture::capture_frame(CapturedFrame& out_frame) {
    if (!ensure_pipewire_started()) {
        return false;
    }

    uint32_t w = 0;
    uint32_t h = 0;
    {
        std::unique_lock<std::mutex> lk(frame_mu_);
        // Only wait when waiting for the very first frame (session start or stream reset).
        // In steady state never block HostEngine's pacing loop on idle compositor frames.
        if (deliver_bgra_.empty() && deliver_dmabuf_fd_ < 0 && !has_fresh_frame_) {
            frame_cv_.wait_for(lk, std::chrono::milliseconds(25), [&]() {
                return has_fresh_frame_ || stream_broken_.load();
            });
        }
        if (has_fresh_frame_ && (!ready_bgra_.empty() || ready_dmabuf_fd_ >= 0) &&
            frame_w_ > 0 && frame_h_ > 0) {
            deliver_bgra_.swap(ready_bgra_);
            if (deliver_dmabuf_fd_ >= 0) {
                ::close(deliver_dmabuf_fd_);
                deliver_dmabuf_fd_ = -1;
            }
            deliver_dmabuf_fd_ = ready_dmabuf_fd_;
            ready_dmabuf_fd_ = -1;
            deliver_drm_format_ = ready_drm_format_;
            deliver_drm_modifier_ = ready_drm_modifier_;
            deliver_dmabuf_offset_ = ready_dmabuf_offset_;
            deliver_dmabuf_stride_ = ready_dmabuf_stride_;
            deliver_dmabuf_size_ = ready_dmabuf_size_;
            deliver_w_ = frame_w_;
            deliver_h_ = frame_h_;
            has_fresh_frame_ = false;
            last_delivered_seq_ = frame_seq_;
        }
        if ((deliver_bgra_.empty() && deliver_dmabuf_fd_ < 0) || deliver_w_ == 0 || deliver_h_ == 0) {
            return false;
        }
        w = deliver_w_;
        h = deliver_h_;
    }

    out_frame.width = w;
    out_frame.height = h;
    out_frame.stride = w * 4;
    out_frame.capture_ts_us = now_us();
    out_frame.bgra_data = deliver_bgra_.empty() ? nullptr : deliver_bgra_.data();
    out_frame.dmabuf_fd = deliver_dmabuf_fd_;
    out_frame.drm_format = deliver_drm_format_;
    out_frame.drm_modifier = deliver_drm_modifier_;
    out_frame.dmabuf_offset = deliver_dmabuf_offset_;
    out_frame.dmabuf_stride = deliver_dmabuf_stride_;
    out_frame.dmabuf_size = deliver_dmabuf_size_;
    return true;
}

bool WaylandScreenCapture::query_cursor(CursorImage& out_cursor, uint32_t& last_serial) {
    // When portal embeds cursor into the video frames, emit one invisible cursor event
    // so the remote viewer hides its local OS cursor instead of showing double cursors.
    if (portal_ && portal_->is_active() && portal_->cursor_embedded()) {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (!cursor_hidden_sent_ || last_serial == 0) {
            cursor_hidden_sent_ = true;
            last_serial = 1;
            out_cursor.serial = 1;
            out_cursor.width = 0;
            out_cursor.height = 0;
            out_cursor.hot_x = 0;
            out_cursor.hot_y = 0;
            out_cursor.visible = false;
            out_cursor.rgba.clear();
            return true;
        }
        return false;
    }

    // With cursor_mode = HIDDEN on wlroots/labwc, probe XWayland XFixes + active focus
    // to detect when a Proton/Steam/X11 game hides or unlocks the mouse cursor.
    std::lock_guard<std::mutex> lk(state_mu_);
    if (!xwayland_checked_) {
        xwayland_checked_ = true;
        std::string disp_name;
        Display* xd = open_live_x11_display(&disp_name);
        if (xd) {
            int ev = 0, err = 0;
            if (XFixesQueryExtension(xd, &ev, &err)) {
                xwayland_dpy_ = xd;
                xwayland_xfixes_ok_ = true;
                std::cout << "[WaylandCapture] Auto Game Lock monitoring XWayland on DISPLAY="
                          << disp_name << std::endl;
            } else {
                XCloseDisplay(xd);
            }
        }
    }
    if (!xwayland_dpy_ || !xwayland_xfixes_ok_) {
        return false;
    }

    Display* xd = static_cast<Display*>(xwayland_dpy_);
    Window focus_win = None;
    int revert_to = 0;
    XGetInputFocus(xd, &focus_win, &revert_to);
    bool xwayland_focused = (focus_win != None && focus_win != PointerRoot);

    // Wine/Proton WM_TAKE_FOCUS games (e.g. Overwatch, Aion) often leave XGetInputFocus == PointerRoot (0x1),
    // so check whether a large top-level XWayland window is mapped, throttled to 2 Hz (500ms).
    bool has_large_xwayland_win = false;
    if (!xwayland_focused) {
        const uint64_t t_now = now_us();
        if (last_xtree_check_us_ == 0 || (t_now - last_xtree_check_us_) >= 500000ULL) {
            last_xtree_check_us_ = t_now;
            bool found_large = false;
            Window r_ret = None, p_ret = None;
            Window* children = nullptr;
            unsigned int nchildren = 0;
            if (XQueryTree(xd, DefaultRootWindow(xd), &r_ret, &p_ret, &children, &nchildren) && children) {
                for (unsigned int i = 0; i < nchildren; ++i) {
                    XWindowAttributes wa{};
                    if (XGetWindowAttributes(xd, children[i], &wa) &&
                        wa.map_state == IsViewable &&
                        wa.width >= 640 && wa.height >= 480) {
                        found_large = true;
                        break;
                    }
                }
                XFree(children);
            }
            cached_large_xwayland_win_ = found_large;
        }
        has_large_xwayland_win = cached_large_xwayland_win_;
    }

    XFixesCursorImage* ci = XFixesGetCursorImage(xd);
    bool has_visible_pixel = false;
    if (ci && ci->pixels && ci->width > 0 && ci->height > 0) {
        size_t count = static_cast<size_t>(ci->width) * ci->height;
        for (size_t i = 0; i < count; ++i) {
            if (((static_cast<uint32_t>(ci->pixels[i]) >> 24) & 0xFFu) != 0u) {
                has_visible_pixel = true;
                break;
            }
        }
    }
    bool game_cursor_hidden = (xwayland_focused || has_large_xwayland_win) &&
                              (!ci || ci->width == 0 || ci->height == 0 || !has_visible_pixel);
    if (ci) XFree(ci);

    if (game_cursor_hidden != last_game_cursor_hidden_) {
        last_game_cursor_hidden_ = game_cursor_hidden;
        std::cout << "[WaylandCapture] XWayland cursor state -> "
                  << (game_cursor_hidden ? "HIDDEN (Auto Game Mode ON)" : "VISIBLE (Auto Game Mode OFF)")
                  << std::endl;
        ++last_serial;
        if (last_serial == 0) ++last_serial;
        out_cursor.serial = last_serial;
        out_cursor.width = 0;
        out_cursor.height = 0;
        out_cursor.hot_x = game_cursor_hidden ? 1 : 0; // hot_x=1 distinguishes game lock from embed-cursor
        out_cursor.hot_y = 0;
        out_cursor.visible = !game_cursor_hidden;
        out_cursor.rgba.clear();
        return true;
    }
    return false;
}

void WaylandScreenCapture::set_privacy_mode(bool) {}

void WaylandScreenCapture::resync_stream_after_mode_change(uint32_t expected_w, uint32_t expected_h) {
    bool stream_running = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        stream_running = (pw_stream_ != nullptr);
    }
    if (!stream_running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        return;
    }

    bool matched = false;
    uint32_t old_w = 0, old_h = 0;
    {
        std::unique_lock<std::mutex> lk(frame_mu_);
        old_w = deliver_w_ ? deliver_w_ : frame_w_;
        old_h = deliver_h_ ? deliver_h_ : frame_h_;
        auto deadline = std::chrono::milliseconds(expected_w > 0 ? 450 : 350);
        matched = frame_cv_.wait_for(lk, deadline, [&]() {
            if (stream_broken_.load()) return false;
            if (!has_fresh_frame_ || frame_w_ == 0 || frame_h_ == 0) return false;
            if (expected_w > 0 && expected_h > 0) {
                return frame_w_ == expected_w && frame_h_ == expected_h;
            }
            return frame_w_ != old_w || frame_h_ != old_h;
        });
        if (matched && !ready_bgra_.empty()) {
            deliver_bgra_.swap(ready_bgra_);
            deliver_w_ = frame_w_;
            deliver_h_ = frame_h_;
            has_fresh_frame_ = false;
            last_delivered_seq_ = frame_seq_;
        }
    }

    if (matched) return;

    // If portal stream remained stuck on old constraints/resolution, cleanly recycle PipeWire/portal
    // so next capture_frame() starts at the exact new resolution.
    stop_pipewire();
    if (portal_ && !portal_->has_portal_pointer()) {
        portal_->close();
    }
    {
        std::lock_guard<std::mutex> lk(frame_mu_);
        deliver_bgra_.clear();
        ready_bgra_.clear();
        neg_w_ = 0;
        neg_h_ = 0;
        frame_w_ = 0;
        frame_h_ = 0;
        deliver_w_ = 0;
        deliver_h_ = 0;
        has_frame_ = false;
        has_fresh_frame_ = false;
    }
}

bool WaylandScreenCapture::set_resolution(uint16_t width, uint16_t height) {
    if (width < 320 || height < 240) return false;
    width &= ~1u;
    height &= ~1u;

    std::string target_out;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (selected_index_ < probed_output_names_.size()) {
            target_out = probed_output_names_[selected_index_];
        }
    }
    if (target_out.empty()) {
        auto disps = list_displays();
        uint16_t idx = selected_index_ < disps.size() ? selected_index_ : 0;
        if (idx < disps.size()) target_out = disps[idx].name;
    }
    if (target_out.empty() || target_out == "Wayland Display") return false;

    std::string mode = std::to_string(width) + "x" + std::to_string(height);
    std::string applied_tool;

    const char* hypr_sig = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
    const char* sway_sock = std::getenv("SWAYSOCK");

    if (hypr_sig && *hypr_sig && find_executable_in_path("hyprctl")) {
        std::string arg = target_out + "," + mode + "@60,auto,1";
        if (run_cmd_capture("hyprctl", {"keyword", "monitor", arg}, nullptr, nullptr)) {
            applied_tool = "hyprctl";
        }
    }
    if (applied_tool.empty() && sway_sock && *sway_sock && find_executable_in_path("swaymsg")) {
        std::string mode60 = mode + "@60Hz";
        if (run_cmd_capture("swaymsg", {"output", target_out, "mode", mode60}, nullptr, nullptr) ||
            run_cmd_capture("swaymsg", {"output", target_out, "mode", "--custom", mode60}, nullptr, nullptr)) {
            applied_tool = "swaymsg";
        }
    }
    if (applied_tool.empty() && find_executable_in_path("wlr-randr")) {
        if (run_cmd_capture("wlr-randr", {"--output", target_out, "--mode", mode}, nullptr, nullptr) ||
            run_cmd_capture("wlr-randr", {"--output", target_out, "--custom-mode", mode + "@60Hz"}, nullptr, nullptr) ||
            run_cmd_capture("wlr-randr", {"--output", target_out, "--custom-mode", mode + "@50Hz"}, nullptr, nullptr) ||
            run_cmd_capture("wlr-randr", {"--output", target_out, "--custom-mode", mode + "@30Hz"}, nullptr, nullptr) ||
            run_cmd_capture("wlr-randr", {"--output", target_out, "--custom-mode", mode}, nullptr, nullptr)) {
            applied_tool = "wlr-randr";
        }
    }
    if (applied_tool.empty() && find_executable_in_path("kscreen-doctor")) {
        std::string arg = "output." + target_out + ".mode." + mode + "@60";
        if (run_cmd_capture("kscreen-doctor", {arg}, nullptr, nullptr)) {
            applied_tool = "kscreen-doctor";
        }
    }

    if (applied_tool.empty()) return false;

    if (!has_orig_res_) {
        orig_output_name_ = target_out;
        has_orig_res_ = true;
    }
    active_res_tool_ = applied_tool;
    resync_stream_after_mode_change(width, height);
    return true;
}

void WaylandScreenCapture::restore_resolution_internal(bool resync_stream) {
    if (!has_orig_res_ || orig_output_name_.empty()) return;
    bool ok = false;
    if (active_res_tool_ == "hyprctl" && find_executable_in_path("hyprctl")) {
        std::string arg = orig_output_name_ + ",preferred,auto,1";
        ok = run_cmd_capture("hyprctl", {"keyword", "monitor", arg}, nullptr, nullptr);
    } else if (active_res_tool_ == "swaymsg" && find_executable_in_path("swaymsg")) {
        ok = run_cmd_capture("swaymsg", {"output", orig_output_name_, "mode", "--preferred"}, nullptr, nullptr);
    } else if (active_res_tool_ == "wlr-randr" && find_executable_in_path("wlr-randr")) {
        ok = run_cmd_capture("wlr-randr", {"--output", orig_output_name_, "--preferred"}, nullptr, nullptr);
    }
    has_orig_res_ = false;
    orig_output_name_.clear();
    active_res_tool_.clear();
    if (ok && resync_stream) {
        resync_stream_after_mode_change(0, 0);
    }
}

void WaylandScreenCapture::restore_resolution() {
    restore_resolution_internal(true);
}

bool WaylandScreenCapture::ensure_virtual_display(uint16_t, uint16_t, uint16_t, bool,
                                                  RemoteDisplayInfo*) {
    return false;
}

void WaylandScreenCapture::destroy_virtual_display() {}

bool WaylandScreenCapture::has_virtual_display() const {
    return false;
}

std::string WaylandScreenCapture::virtual_display_backend_name() const {
    const char* cur = std::getenv("XDG_CURRENT_DESKTOP");
    const char* ses = std::getenv("XDG_SESSION_DESKTOP");
    std::string d = std::string(cur ? cur : "") + " " + (ses ? ses : "");
    for (char& ch : d) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (d.find("hyprland") != std::string::npos) return "wayland-hyprland";
    if (d.find("sway") != std::string::npos) return "wayland-sway";
    if (d.find("kde") != std::string::npos || d.find("plasma") != std::string::npos) return "wayland-kde";
    if (d.find("gnome") != std::string::npos) return "wayland-gnome";
    if (d.find("wlroots") != std::string::npos || d.find("labwc") != std::string::npos ||
        d.find("river") != std::string::npos || d.find("niri") != std::string::npos) {
        return "wayland-wlroots";
    }
    return "wayland-portal";
}

// ============================================================================
// WaylandClipboard (wl-paste / wl-copy safe fork/execvp)
// ============================================================================
WaylandClipboard::~WaylandClipboard() {
    stop();
}

void WaylandClipboard::start(std::function<void(const std::string&)> on_local_change) {
    stop();
    on_change_ = std::move(on_local_change);
    has_wl_tools_ = find_executable_in_path("wl-paste") && find_executable_in_path("wl-copy");
    if (!has_wl_tools_) {
        return;
    }
    running_ = true;
    thread_ = std::thread(&WaylandClipboard::run, this);
}

void WaylandClipboard::stop() {
    running_ = false;
    if (thread_.joinable()) {
        thread_.join();
    }
}

void WaylandClipboard::set_text(const std::string& text) {
    if (!has_wl_tools_ || text.empty()) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        last_seen_text_ = text;
    }
    run_cmd_capture("wl-copy", {"--type", "text/plain;charset=utf-8"}, nullptr, &text);
}

void WaylandClipboard::run() {
    while (running_) {
        std::string txt;
        if (run_cmd_capture("wl-paste", {"--no-newline", "--type", "text/plain;charset=utf-8"}, &txt, nullptr) &&
            !txt.empty()) {
            bool notify = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (txt != last_seen_text_) {
                    last_seen_text_ = txt;
                    notify = true;
                }
            }
            if (notify && on_change_) {
                on_change_(txt);
            }
        }
        for (int i = 0; i < 4 && running_; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

} // namespace novadesk
