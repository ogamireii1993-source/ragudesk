#include "x11_capture.hpp"
#include "../../core/session.hpp"

#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/dpms.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace novadesk {

namespace {
std::once_flag g_x11_threads_once;
std::atomic<bool> g_x11_err_flag{false};

int temp_x_error_handler(Display*, XErrorEvent*) {
    g_x11_err_flag = true;
    return 0;
}
} // namespace

void ensure_x11_threads() {
    std::call_once(g_x11_threads_once, []() {
        XInitThreads();
    });
}

Display* open_live_x11_display(std::string* out_display_name) {
    ensure_x11_threads();
    std::vector<std::string> candidates;
    const char* env_disp = std::getenv("DISPLAY");
    if (env_disp && *env_disp) {
        candidates.emplace_back(env_disp);
    }

    std::vector<int> sock_nums;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/tmp/.X11-unix", ec)) {
        std::string name = entry.path().filename().string();
        if (name.size() >= 2 && name[0] == 'X' &&
            std::all_of(name.begin() + 1, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
            sock_nums.push_back(std::stoi(name.substr(1)));
        }
    }
    std::sort(sock_nums.begin(), sock_nums.end());
    // Prefer XWayland sockets (:1, :2, ...) over :0 if DISPLAY wasn't usable
    for (int num : sock_nums) {
        if (num == 0) continue;
        std::string cand = ":" + std::to_string(num);
        if (std::find(candidates.begin(), candidates.end(), cand) == candidates.end()) {
            candidates.push_back(std::move(cand));
        }
    }
    if (std::find(sock_nums.begin(), sock_nums.end(), 0) != sock_nums.end() &&
        std::find(candidates.begin(), candidates.end(), ":0") == candidates.end()) {
        candidates.emplace_back(":0");
    }

    for (const auto& cand : candidates) {
        Display* d = XOpenDisplay(cand.c_str());
        if (d) {
            if (out_display_name) *out_display_name = cand;
            return d;
        }
    }
    return nullptr;
}

X11ScreenCapture::X11ScreenCapture() {
    ensure_x11_threads();
    dpy_ = XOpenDisplay(nullptr);
    if (dpy_) {
        root_ = DefaultRootWindow(dpy_);
        use_shm_ = XShmQueryExtension(dpy_) != False;
        int ev_base = 0, err_base = 0;
        xfixes_ok_ = XFixesQueryExtension(dpy_, &ev_base, &err_base) != False;
        refresh_displays_locked();
        select_display_locked(0);
    }
}

X11ScreenCapture::~X11ScreenCapture() {
    destroy_virtual_display();
    restore_resolution();
    std::lock_guard<std::mutex> lk(mu_);
    if (privacy_active_ && dpy_) {
        DPMSForceLevel(dpy_, DPMSModeOn);
        XFlush(dpy_);
    }
    destroy_shm();
    if (dpy_) {
        XCloseDisplay(dpy_);
        dpy_ = nullptr;
    }
}

std::vector<RemoteDisplayInfo> X11ScreenCapture::list_displays() {
    std::lock_guard<std::mutex> lk(mu_);
    return refresh_displays_locked();
}

std::vector<RemoteDisplayInfo> X11ScreenCapture::refresh_displays_locked() {
    std::vector<RemoteDisplayInfo> out;
    if (!dpy_) return out;

    XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy_, root_);
    if (!res) res = XRRGetScreenResources(dpy_, root_);

    if (res) {
        RROutput primary_out = XRRGetOutputPrimary(dpy_, root_);
        uint16_t idx = 0;
        for (int i = 0; i < res->noutput; ++i) {
            XRROutputInfo* oinfo = XRRGetOutputInfo(dpy_, res, res->outputs[i]);
            if (!oinfo) continue;
            if (oinfo->connection == RR_Connected && oinfo->crtc != None) {
                XRRCrtcInfo* cinfo = XRRGetCrtcInfo(dpy_, res, oinfo->crtc);
                if (cinfo && cinfo->width > 0 && cinfo->height > 0) {
                    RemoteDisplayInfo d;
                    d.index = idx++;
                    d.x = cinfo->x;
                    d.y = cinfo->y;
                    d.width = static_cast<uint16_t>(cinfo->width);
                    d.height = static_cast<uint16_t>(cinfo->height);
                    d.is_primary = (res->outputs[i] == primary_out) ? 1 : 0;
                    d.name = oinfo->name ? std::string(oinfo->name) : ("Display-" + std::to_string(d.index));

                    uint16_t hz = 60;
                    for (int m = 0; m < res->nmode; ++m) {
                        if (res->modes[m].id == cinfo->mode) {
                            const auto& mode = res->modes[m];
                            if (mode.hTotal > 0 && mode.vTotal > 0) {
                                hz = static_cast<uint16_t>(
                                    mode.dotClock / (static_cast<double>(mode.hTotal) * mode.vTotal) + 0.5);
                            }
                            break;
                        }
                    }
                    d.refresh_hz = hz > 0 ? hz : 60;
                    out.push_back(std::move(d));
                }
                if (cinfo) XRRFreeCrtcInfo(cinfo);
            }
            XRRFreeOutputInfo(oinfo);
        }
        XRRFreeScreenResources(res);
    }

    if (out.empty()) {
        int scr = DefaultScreen(dpy_);
        RemoteDisplayInfo d;
        d.index = 0;
        d.x = 0;
        d.y = 0;
        d.width = static_cast<uint16_t>(DisplayWidth(dpy_, scr));
        d.height = static_cast<uint16_t>(DisplayHeight(dpy_, scr));
        d.refresh_hz = 60;
        d.is_primary = 1;
        d.name = "X11-Screen0";
        out.push_back(std::move(d));
    }

    cached_displays_ = out;
    return out;
}

bool X11ScreenCapture::select_display(uint16_t index) {
    std::lock_guard<std::mutex> lk(mu_);
    return select_display_locked(index);
}

bool X11ScreenCapture::select_display_locked(uint16_t index) {
    if (cached_displays_.empty()) return false;
    if (index >= cached_displays_.size()) index = 0;
    selected_index_ = index;
    const auto& d = cached_displays_[index];
    cap_x_ = d.x;
    cap_y_ = d.y;
    cap_w_ = d.width;
    cap_h_ = d.height;
    return true;
}

namespace {
bool is_safe_output_name(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (unsigned char c : s) {
        if (!std::isalnum(c) && c != '-' && c != '_') return false;
    }
    return true;
}

bool run_xrandr_args(const std::vector<std::string>& args) {
    pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid == 0) {
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>("xrandr"));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp("xrandr", argv.data());
        ::_exit(127);
    }
    int status = 0;
    if (::waitpid(pid, &status, 0) < 0) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
} // namespace

bool X11ScreenCapture::set_resolution(uint16_t width, uint16_t height) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return false;
    if (cached_displays_.empty()) refresh_displays_locked();
    if (cached_displays_.empty()) return false;

    uint16_t idx = (selected_index_ < cached_displays_.size()) ? selected_index_ : 0;
    const auto& cur = cached_displays_[idx];
    if (!is_safe_output_name(cur.name)) return false;

    uint16_t target_w = width;
    uint16_t target_h = height;
    sanitize_stream_resolution(target_w, target_h);
    if (target_w == 0 || target_h == 0) return false;

    if (!has_orig_res_) {
        has_orig_res_ = true;
        orig_output_name_ = cur.name;
        orig_w_ = cur.width;
        orig_h_ = cur.height;
    }

    // Check if the output natively advertises an exact mode for (target_w, target_h)
    bool has_exact_mode = false;
    XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy_, root_);
    if (res) {
        for (int i = 0; i < res->noutput && !has_exact_mode; ++i) {
            XRROutputInfo* oinfo = XRRGetOutputInfo(dpy_, res, res->outputs[i]);
            if (!oinfo) continue;
            if (oinfo->name && cur.name == oinfo->name) {
                for (int m = 0; m < oinfo->nmode; ++m) {
                    for (int rm = 0; rm < res->nmode; ++rm) {
                        if (res->modes[rm].id == oinfo->modes[m] &&
                            res->modes[rm].width == target_w &&
                            res->modes[rm].height == target_h) {
                            has_exact_mode = true;
                            break;
                        }
                    }
                    if (has_exact_mode) break;
                }
            }
            XRRFreeOutputInfo(oinfo);
        }
        XRRFreeScreenResources(res);
    }

    std::string target_str = std::to_string(target_w) + "x" + std::to_string(target_h);
    std::string orig_str = std::to_string(orig_w_) + "x" + std::to_string(orig_h_);
    bool ok = false;
    if (has_exact_mode) {
        ok = run_xrandr_args({"--output", cur.name, "--mode", target_str, "--scale", "1x1"});
    } else {
        ok = run_xrandr_args({"--output", cur.name, "--mode", orig_str,
                              "--fb", target_str, "--scale-from", target_str});
    }
    if (!ok) return false;

    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    XSync(dpy_, False);
    refresh_x11_compositor_and_shell();
    refresh_displays_locked();
    select_display_locked(idx);
    destroy_shm();
    return true;
}

void X11ScreenCapture::restore_resolution() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_ || !has_orig_res_) return;
    has_orig_res_ = false;
    if (!is_safe_output_name(orig_output_name_)) return;

    std::string orig_str = std::to_string(orig_w_) + "x" + std::to_string(orig_h_);
    run_xrandr_args({"--output", orig_output_name_, "--mode", orig_str,
                     "--scale", "1x1", "--fb", orig_str});
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    XSync(dpy_, False);
    refresh_x11_compositor_and_shell();
    refresh_displays_locked();
    select_display_locked(selected_index_);
    destroy_shm();
}

bool X11ScreenCapture::ensure_virtual_display(uint16_t width,
                                              uint16_t height,
                                              uint16_t refresh_hz,
                                              bool solo_mode,
                                              RemoteDisplayInfo* out_info) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return false;
    if (!vdisp_.ensure(dpy_, root_, width, height, refresh_hz, solo_mode, out_info)) {
        return false;
    }
    refresh_displays_locked();
    uint16_t vidx = 0;
    bool found = false;
    for (const auto& d : cached_displays_) {
        if (d.name == vdisp_.output_name()) {
            vidx = d.index;
            if (out_info) *out_info = d;
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }
    select_display_locked(vidx);
    destroy_shm();
    shm_consec_failures_ = 0;
    return true;
}

void X11ScreenCapture::destroy_virtual_display() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_ || !vdisp_.is_active()) return;
    vdisp_.destroy(dpy_, root_);
    refresh_displays_locked();
    select_display_locked(0);
    destroy_shm();
    shm_consec_failures_ = 0;
}

bool X11ScreenCapture::has_virtual_display() const {
    return vdisp_.is_active();
}

std::string X11ScreenCapture::virtual_display_backend_name() const {
    return vdisp_.backend_name();
}

void X11ScreenCapture::destroy_shm() {
    if (shm_attached_ && dpy_) {
        XShmDetach(dpy_, &shminfo_);
        shm_attached_ = false;
    }
    if (shm_img_) {
        XDestroyImage(shm_img_);
        shm_img_ = nullptr;
    }
    if (shminfo_.shmaddr && shminfo_.shmaddr != reinterpret_cast<char*>(-1)) {
        shmdt(shminfo_.shmaddr);
        shminfo_.shmaddr = nullptr;
    }
    if (shminfo_.shmid >= 0) {
        shmctl(shminfo_.shmid, IPC_RMID, nullptr);
        shminfo_.shmid = -1;
    }
}

bool X11ScreenCapture::ensure_shm(uint32_t w, uint32_t h) {
    if (shm_img_ && static_cast<uint32_t>(shm_img_->width) == w &&
        static_cast<uint32_t>(shm_img_->height) == h) {
        return true;
    }
    destroy_shm();
    shminfo_.shmid = -1;
    shminfo_.shmaddr = nullptr;

    int scr = DefaultScreen(dpy_);
    Visual* vis = DefaultVisual(dpy_, scr);
    int depth = DefaultDepth(dpy_, scr);

    shm_img_ = XShmCreateImage(dpy_, vis, static_cast<unsigned int>(depth),
                               ZPixmap, nullptr, &shminfo_, w, h);
    if (!shm_img_) return false;

    size_t sz = static_cast<size_t>(shm_img_->bytes_per_line) * static_cast<size_t>(shm_img_->height);
    shminfo_.shmid = shmget(IPC_PRIVATE, sz, IPC_CREAT | 0600);
    if (shminfo_.shmid < 0) {
        destroy_shm();
        return false;
    }
    shminfo_.shmaddr = static_cast<char*>(shmat(shminfo_.shmid, nullptr, 0));
    if (shminfo_.shmaddr == reinterpret_cast<char*>(-1)) {
        shminfo_.shmaddr = nullptr;
        destroy_shm();
        return false;
    }
    shm_img_->data = shminfo_.shmaddr;
    shminfo_.readOnly = False;

    g_x11_err_flag = false;
    auto prev = XSetErrorHandler(temp_x_error_handler);
    Status st = XShmAttach(dpy_, &shminfo_);
    XSync(dpy_, False);
    XSetErrorHandler(prev);

    if (!st || g_x11_err_flag) {
        destroy_shm();
        return false;
    }
    // Mark for immediate removal on detach/exit
    shmctl(shminfo_.shmid, IPC_RMID, nullptr);
    shminfo_.shmid = -1;
    shm_attached_ = true;
    return true;
}

bool X11ScreenCapture::capture_frame(CapturedFrame& out_frame) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_ || cap_w_ == 0 || cap_h_ == 0) return false;

    if (++geom_poll_counter_ >= 60) {
        geom_poll_counter_ = 0;
        int32_t prev_x = cap_x_, prev_y = cap_y_;
        uint32_t prev_w = cap_w_, prev_h = cap_h_;
        refresh_displays_locked();
        select_display_locked(selected_index_);
        if (cap_x_ != prev_x || cap_y_ != prev_y || cap_w_ != prev_w || cap_h_ != prev_h) {
            destroy_shm();
        }
    }

    out_frame.capture_ts_us = steady_now_us();

    if (use_shm_ && ensure_shm(cap_w_, cap_h_)) {
        g_x11_err_flag = false;
        auto prev = XSetErrorHandler(temp_x_error_handler);
        Bool ok = XShmGetImage(dpy_, root_, shm_img_, cap_x_, cap_y_, AllPlanes);
        XSync(dpy_, False);
        XSetErrorHandler(prev);
        if (ok && !g_x11_err_flag) {
            shm_consec_failures_ = 0;
            out_frame.width = cap_w_;
            out_frame.height = cap_h_;
            out_frame.stride = static_cast<uint32_t>(shm_img_->bytes_per_line);
            out_frame.bgra_data = reinterpret_cast<const uint8_t*>(shm_img_->data);
            return true;
        }
        destroy_shm();
        refresh_displays_locked();
        select_display_locked(selected_index_);
        if (++shm_consec_failures_ < 10) {
            // Likely a transient RandR layout transition; retry SHM next frame.
            return false;
        }
        use_shm_ = false;
    }

    // Fallback: XGetImage (also guarded against transient BadMatch during resize)
    g_x11_err_flag = false;
    auto prev = XSetErrorHandler(temp_x_error_handler);
    XImage* img = XGetImage(dpy_, root_, cap_x_, cap_y_, cap_w_, cap_h_, AllPlanes, ZPixmap);
    XSync(dpy_, False);
    XSetErrorHandler(prev);
    if (!img || g_x11_err_flag) {
        if (img) XDestroyImage(img);
        refresh_displays_locked();
        select_display_locked(selected_index_);
        return false;
    }
    size_t sz = static_cast<size_t>(img->bytes_per_line) * static_cast<size_t>(img->height);
    fallback_buf_.resize(sz);
    std::memcpy(fallback_buf_.data(), img->data, sz);
    out_frame.width = cap_w_;
    out_frame.height = cap_h_;
    out_frame.stride = static_cast<uint32_t>(img->bytes_per_line);
    out_frame.bgra_data = fallback_buf_.data();
    XDestroyImage(img);
    return true;
}

bool X11ScreenCapture::query_cursor(CursorImage& out_cursor, uint32_t& last_serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_ || !xfixes_ok_) return false;
    XFixesCursorImage* ci = XFixesGetCursorImage(dpy_);
    if (!ci) return false;

    uint32_t serial = static_cast<uint32_t>(ci->cursor_serial);
    if (serial == last_serial) {
        XFree(ci);
        return false;
    }
    last_serial = serial;

    out_cursor.serial = serial;
    out_cursor.width = static_cast<uint16_t>(std::min<unsigned short>(ci->width, 256));
    out_cursor.height = static_cast<uint16_t>(std::min<unsigned short>(ci->height, 256));
    out_cursor.hot_x = ci->xhot;
    out_cursor.hot_y = ci->yhot;
    out_cursor.rgba.resize(static_cast<size_t>(out_cursor.width) * out_cursor.height * 4);

    // XFixesCursorImage pixels are unsigned long (64-bit on x86_64) in ARGB (0xAARRGGBB).
    // Un-premultiply to straight RGBA8888 for SDL3 / Cocoa.
    bool has_visible_pixel = false;
    for (uint16_t y = 0; y < out_cursor.height; ++y) {
        for (uint16_t x = 0; x < out_cursor.width; ++x) {
            uint32_t px = static_cast<uint32_t>(ci->pixels[y * ci->width + x]);
            uint8_t a = static_cast<uint8_t>((px >> 24) & 0xFF);
            if (a > 0) has_visible_pixel = true;
            uint8_t r = static_cast<uint8_t>((px >> 16) & 0xFF);
            uint8_t g = static_cast<uint8_t>((px >> 8) & 0xFF);
            uint8_t b = static_cast<uint8_t>(px & 0xFF);
            if (a > 0 && a < 255) {
                r = static_cast<uint8_t>(std::min<int>(255, (r * 255) / a));
                g = static_cast<uint8_t>(std::min<int>(255, (g * 255) / a));
                b = static_cast<uint8_t>(std::min<int>(255, (b * 255) / a));
            }
            size_t dst = (static_cast<size_t>(y) * out_cursor.width + x) * 4;
            out_cursor.rgba[dst + 0] = r;
            out_cursor.rgba[dst + 1] = g;
            out_cursor.rgba[dst + 2] = b;
            out_cursor.rgba[dst + 3] = a;
        }
    }
    out_cursor.visible = (ci->width > 0 && ci->height > 0 && has_visible_pixel);
    if (!out_cursor.visible) {
        out_cursor.width = 0;
        out_cursor.height = 0;
        out_cursor.hot_x = 1; // Signal hidden/locked game cursor for Auto Game Lock
        out_cursor.hot_y = 0;
        out_cursor.rgba.clear();
    }
    XFree(ci);
    return true;
}

void X11ScreenCapture::set_privacy_mode(bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return;
    int dummy = 0;
    if (DPMSQueryExtension(dpy_, &dummy, &dummy)) {
        DPMSEnable(dpy_);
        DPMSForceLevel(dpy_, enabled ? DPMSModeOff : DPMSModeOn);
        XFlush(dpy_);
        privacy_active_ = enabled;
    }
}

// ============================================================================
// X11Clipboard
// ============================================================================
X11Clipboard::~X11Clipboard() {
    stop();
}

void X11Clipboard::start(std::function<void(const std::string&)> on_local_change) {
    stop();
    ensure_x11_threads();
    on_change_ = std::move(on_local_change);
    running_ = true;
    thread_ = std::thread(&X11Clipboard::run, this);
}

void X11Clipboard::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void X11Clipboard::set_text(const std::string& text) {
    std::lock_guard<std::mutex> lk(mu_);
    pending_set_ = text;
    has_pending_set_ = true;
}

void X11Clipboard::run() {
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) return;

    Window root = DefaultRootWindow(dpy);
    Window win = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);

    Atom clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    Atom utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    Atom targets = XInternAtom(dpy, "TARGETS", False);
    Atom prop = XInternAtom(dpy, "NOVADESK_CLIP", False);

    int ev_base = 0, err_base = 0;
    if (XFixesQueryExtension(dpy, &ev_base, &err_base)) {
        XFixesSelectSelectionInput(dpy, root, clipboard, XFixesSetSelectionOwnerNotifyMask);
    }

    auto last_poll = std::chrono::steady_clock::now();
    bool waiting_convert = false;

    while (running_) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (has_pending_set_) {
                owned_text_ = pending_set_;
                last_seen_text_ = pending_set_;
                has_pending_set_ = false;
                XSetSelectionOwner(dpy, clipboard, win, CurrentTime);
                XFlush(dpy);
            }
        }

        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == SelectionRequest) {
                const auto& req = ev.xselectionrequest;
                XSelectionEvent resp{};
                resp.type = SelectionNotify;
                resp.display = req.display;
                resp.requestor = req.requestor;
                resp.selection = req.selection;
                resp.target = req.target;
                resp.time = req.time;
                resp.property = None;

                if (req.target == targets) {
                    Atom supported[2] = {utf8, XA_STRING};
                    XChangeProperty(dpy, req.requestor, req.property, XA_ATOM, 32,
                                    PropModeReplace, reinterpret_cast<unsigned char*>(supported), 2);
                    resp.property = req.property;
                } else if (req.target == utf8 || req.target == XA_STRING) {
                    std::string text;
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        text = owned_text_;
                    }
                    XChangeProperty(dpy, req.requestor, req.property, req.target, 8,
                                    PropModeReplace, reinterpret_cast<const unsigned char*>(text.data()),
                                    static_cast<int>(text.size()));
                    resp.property = req.property;
                }
                XSendEvent(dpy, req.requestor, False, 0, reinterpret_cast<XEvent*>(&resp));
                XFlush(dpy);
            } else if (ev.type == SelectionNotify && ev.xselection.property != None) {
                waiting_convert = false;
                Atom actual_type = None;
                int actual_fmt = 0;
                unsigned long nitems = 0, bytes_after = 0;
                unsigned char* data = nullptr;
                if (XGetWindowProperty(dpy, win, prop, 0, 256 * 1024, True, AnyPropertyType,
                                       &actual_type, &actual_fmt, &nitems, &bytes_after, &data) == Success &&
                    data) {
                    std::string txt(reinterpret_cast<char*>(data), nitems);
                    XFree(data);
                    bool changed = false;
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        if (!txt.empty() && txt != last_seen_text_) {
                            last_seen_text_ = txt;
                            changed = true;
                        }
                    }
                    if (changed && on_change_) on_change_(txt);
                }
            }
        }

        auto now = std::chrono::steady_clock::now();
        if (!waiting_convert && now - last_poll >= std::chrono::milliseconds(300)) {
            last_poll = now;
            Window owner = XGetSelectionOwner(dpy, clipboard);
            if (owner != None && owner != win) {
                XConvertSelection(dpy, clipboard, utf8, prop, win, CurrentTime);
                XFlush(dpy);
                waiting_convert = true;
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
}

} // namespace novadesk
