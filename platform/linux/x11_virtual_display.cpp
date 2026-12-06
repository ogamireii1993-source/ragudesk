#include "x11_virtual_display.hpp"

#include <X11/extensions/Xrandr.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace novadesk {

namespace {

constexpr const char* kPrimaryHelperPath = "/usr/local/libexec/ragudesk-vdisplay-helper";
constexpr const char* kLegacyHelperPath = "/usr/local/libexec/novadesk-vdisplay-helper";
constexpr const char* kPkgHelperPath = "/usr/libexec/ragudesk/ragudesk-vdisplay-helper";

const char* resolve_helper_path() {
    if (::access(kPrimaryHelperPath, X_OK) == 0) return kPrimaryHelperPath;
    if (::access(kLegacyHelperPath, X_OK) == 0) return kLegacyHelperPath;
    if (::access(kPkgHelperPath, X_OK) == 0) return kPkgHelperPath;
    return nullptr;
}

bool is_safe_name(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (unsigned char c : s) {
        if (!std::isalnum(c) && c != '-' && c != '_' && c != '.') return false;
    }
    return true;
}

bool run_exec(const std::vector<std::string>& argv_vec, std::string* out_stdout = nullptr) {
    int pipefd[2]{-1, -1};
    if (out_stdout && ::pipe(pipefd) != 0) return false;

    pid_t pid = ::fork();
    if (pid < 0) {
        if (pipefd[0] >= 0) ::close(pipefd[0]);
        if (pipefd[1] >= 0) ::close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        if (out_stdout) {
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
        }
        std::vector<char*> argv;
        argv.reserve(argv_vec.size() + 1);
        for (const auto& s : argv_vec) argv.push_back(const_cast<char*>(s.c_str()));
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    if (pipefd[1] >= 0) ::close(pipefd[1]);
    if (out_stdout && pipefd[0] >= 0) {
        out_stdout->clear();
        char buf[1024];
        ssize_t n = 0;
        while ((n = ::read(pipefd[0], buf, sizeof(buf))) > 0) {
            out_stdout->append(buf, static_cast<size_t>(n));
        }
        ::close(pipefd[0]);
    }

    int status = 0;
    if (::waitpid(pid, &status, 0) < 0) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void calc_fbmm(uint32_t w, uint32_t h, uint32_t& mm_w, uint32_t& mm_h) {
    mm_w = std::max<uint32_t>(1, (w * 254u + 480u) / 960u);
    mm_h = std::max<uint32_t>(1, (h * 254u + 480u) / 960u);
}

std::string find_virtual_output_in_xrandr(Display* dpy, Window root) {
    if (!dpy) return "";
    XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
    if (!res) res = XRRGetScreenResources(dpy, root);
    if (!res) return "";

    std::string found;
    for (int i = 0; i < res->noutput; ++i) {
        XRROutputInfo* oinfo = XRRGetOutputInfo(dpy, res, res->outputs[i]);
        if (!oinfo) continue;
        if (oinfo->name && oinfo->connection == RR_Connected) {
            std::string nm(oinfo->name);
            if (nm.rfind("Virtual", 0) == 0 && is_safe_name(nm)) {
                found = nm;
                XRRFreeOutputInfo(oinfo);
                break;
            }
        }
        XRRFreeOutputInfo(oinfo);
    }
    XRRFreeScreenResources(res);
    return found;
}

bool link_modesetting_provider_to_primary() {
    std::string pout;
    if (!run_exec({"xrandr", "--listproviders"}, &pout)) return false;

    std::string gpu_id;
    std::string ms_id;
    std::istringstream iss(pout);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.rfind("Provider ", 0) != 0) continue;
        auto id_pos = line.find("id: ");
        auto name_pos = line.find("name:");
        if (id_pos == std::string::npos || name_pos == std::string::npos) continue;
        std::istringstream id_ss(line.substr(id_pos + 4));
        std::string id_hex;
        id_ss >> id_hex;
        std::string pname = line.substr(name_pos + 5);
        if (pname.find("modesetting") != std::string::npos && ms_id.empty()) {
            ms_id = id_hex;
        } else if (line.find("Source Output") != std::string::npos && gpu_id.empty()) {
            gpu_id = id_hex;
        }
    }
    if (gpu_id.empty() || ms_id.empty()) return false;
    return run_exec({"xrandr", "--setprovideroutputsource", ms_id, gpu_id});
}

// Build a valid 128-byte VESA EDID 1.4 blob for a given preferred resolution & refresh.
bool write_synthetic_edid(const std::string& path, uint16_t w, uint16_t h, uint16_t hz) {
    uint8_t edid[128]{};
    static constexpr uint8_t kHdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    std::memcpy(edid, kHdr, 8);
    // Manufacturer "NVD" + product 0x1200 + serial 1 + week 1 year 2026
    edid[8] = 0x3A;
    edid[9] = 0xC4;
    edid[10] = 0x00;
    edid[11] = 0x12;
    edid[12] = 0x01;
    edid[16] = 0x01;
    edid[17] = 36;   // 1990 + 36 = 2026
    edid[18] = 1;    // EDID 1.4
    edid[19] = 4;
    edid[20] = 0xA5; // Digital DP 8bpc
    edid[21] = 30;
    edid[22] = 19;
    edid[23] = 0x78;
    edid[24] = 0x26; // RGB + Preferred Timing
    // Chromaticity (standard sRGB)
    edid[25] = 0xEE; edid[26] = 0x95; edid[27] = 0xA3; edid[28] = 0x54; edid[29] = 0x4C;
    edid[30] = 0x99; edid[31] = 0x26; edid[32] = 0x0F; edid[33] = 0x50; edid[34] = 0x54;
    edid[35] = 0x21; edid[36] = 0x08; edid[37] = 0x00;
    for (int i = 38; i < 54; ++i) edid[i] = 0x01;

    // Detailed Timing Descriptor #1 (reduced blanking CVT approx)
    uint16_t hblank = 160;
    uint16_t vblank = 50;
    uint32_t htot = w + hblank;
    uint32_t vtot = h + vblank;
    uint32_t pclk_10khz = std::clamp<uint32_t>((htot * vtot * hz) / 10000u, 2500u, 60000u);
    uint8_t* dtd = edid + 54;
    dtd[0] = static_cast<uint8_t>(pclk_10khz & 0xFF);
    dtd[1] = static_cast<uint8_t>((pclk_10khz >> 8) & 0xFF);
    dtd[2] = static_cast<uint8_t>(w & 0xFF);
    dtd[3] = static_cast<uint8_t>(hblank & 0xFF);
    dtd[4] = static_cast<uint8_t>(((w >> 8) << 4) | ((hblank >> 8) & 0x0F));
    dtd[5] = static_cast<uint8_t>(h & 0xFF);
    dtd[6] = static_cast<uint8_t>(vblank & 0xFF);
    dtd[7] = static_cast<uint8_t>(((h >> 8) << 4) | ((vblank >> 8) & 0x0F));
    dtd[8] = 48;  // hsync offset
    dtd[9] = 32;  // hsync width
    dtd[10] = 0x35; // vsync offset 3, width 5
    dtd[12] = 44; dtd[13] = 190; // ~300x190mm
    dtd[17] = 0x18; // Digital separate sync

    // Descriptor 2: Range limits
    uint8_t* rng = edid + 72;
    rng[3] = 0xFD;
    rng[5] = 24; rng[6] = 120; rng[7] = 24; rng[8] = 220; rng[9] = 60;
    // Descriptor 3: Monitor name
    uint8_t* nm = edid + 90;
    nm[3] = 0xFC;
    std::memcpy(nm + 5, "RaguDeskVirt\n", 13);
    // Descriptor 4: Dummy
    edid[108 + 3] = 0x10;

    uint32_t sum = 0;
    for (int i = 0; i < 127; ++i) sum += edid[i];
    edid[127] = static_cast<uint8_t>((256u - (sum & 0xFFu)) & 0xFFu);

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(edid), 128);
    return ofs.good();
}

void signal_uid_processes_usr1(const char* const* targets, size_t n_targets) {
    uid_t my_uid = ::getuid();
    DIR* dir = ::opendir("/proc");
    if (!dir) return;

    struct dirent* ent = nullptr;
    while ((ent = ::readdir(dir)) != nullptr) {
        const char* p = ent->d_name;
        if (!p || !std::isdigit(static_cast<unsigned char>(*p))) continue;
        bool all_digits = true;
        for (const char* q = p; *q; ++q) {
            if (!std::isdigit(static_cast<unsigned char>(*q))) {
                all_digits = false;
                break;
            }
        }
        if (!all_digits) continue;

        std::string proc_path = std::string("/proc/") + p;
        struct stat st{};
        if (::stat(proc_path.c_str(), &st) != 0 || st.st_uid != my_uid) continue;

        std::ifstream comm_ifs(proc_path + "/comm");
        std::string comm;
        if (!comm_ifs || !std::getline(comm_ifs, comm)) continue;

        for (size_t i = 0; i < n_targets; ++i) {
            if (comm == targets[i]) {
                long pid_val = std::strtol(p, nullptr, 10);
                if (pid_val > 1) {
                    ::kill(static_cast<pid_t>(pid_val), SIGUSR1);
                }
                break;
            }
        }
    }
    ::closedir(dir);
}

} // namespace

void refresh_x11_compositor_and_shell() {
    static constexpr const char* kTargets[] = {
        "picom",
        "raguos-desktop",
        "raguos-menubar",
        "raguos-dock",
    };
    signal_uid_processes_usr1(kTargets, 4);
}

bool X11VirtualDisplay::ensure_vkms_output(Display* dpy, Window root) {
    std::string out = find_virtual_output_in_xrandr(dpy, root);
    if (!out.empty()) {
        virt_output_ = out;
        backend_name_ = "VKMS";
        return true;
    }

    if (const char* helper = resolve_helper_path()) {
        std::string h_out;
        run_exec({"sudo", "-n", helper, "ensure-vkms"}, &h_out);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    link_modesetting_provider_to_primary();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    XSync(dpy, False);

    out = find_virtual_output_in_xrandr(dpy, root);
    if (!out.empty()) {
        virt_output_ = out;
        backend_name_ = "VKMS";
        return true;
    }
    return false;
}

bool X11VirtualDisplay::ensure_amdgpu_fallback_output(Display* dpy, Window root, uint16_t w, uint16_t h, uint16_t hz) {
    const char* helper = resolve_helper_path();
    if (!helper) return false;

    // Locate an unused DRM DP connector under /sys/class/drm/card*-DP-*
    std::string chosen_conn;
    std::string xrandr_guess;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/drm", ec)) {
        std::string name = entry.path().filename().string();
        if (name.find("-DP-") == std::string::npos) continue;
        std::ifstream st(entry.path() / "status");
        std::string sval;
        if (st && (st >> sval) && sval == "disconnected") {
            chosen_conn = name;
            // DRM DP-N usually corresponds to DisplayPort-(N-1) in xf86-video-amdgpu
            auto dp_pos = name.find("-DP-");
            if (dp_pos != std::string::npos) {
                int num = std::atoi(name.substr(dp_pos + 4).c_str());
                if (num > 0) xrandr_guess = "DisplayPort-" + std::to_string(num - 1);
            }
            break;
        }
    }
    if (chosen_conn.empty()) return false;

    std::string edid_path = "/tmp/ragudesk_vdisp_" + std::to_string(::getpid()) + ".edid";
    if (!write_synthetic_edid(edid_path, w, h, hz)) return false;
    if (!run_exec({"sudo", "-n", helper, "amdgpu-on", chosen_conn, edid_path})) {
        std::filesystem::remove(edid_path, ec);
        return false;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    XSync(dpy, False);

    XRRScreenResources* res = XRRGetScreenResources(dpy, root);
    std::string connected_dp;
    if (res) {
        for (int i = 0; i < res->noutput; ++i) {
            XRROutputInfo* oinfo = XRRGetOutputInfo(dpy, res, res->outputs[i]);
            if (!oinfo) continue;
            if (oinfo->name && oinfo->connection == RR_Connected) {
                std::string nm(oinfo->name);
                if (nm == xrandr_guess || nm.rfind("DisplayPort-", 0) == 0 || nm.rfind("DP-", 0) == 0) {
                    bool is_physical_saved = false;
                    for (const auto& s : saved_physical_) {
                        if (s.name == nm) { is_physical_saved = true; break; }
                    }
                    if (!is_physical_saved) {
                        connected_dp = nm;
                        XRRFreeOutputInfo(oinfo);
                        break;
                    }
                }
            }
            XRRFreeOutputInfo(oinfo);
        }
        XRRFreeScreenResources(res);
    }

    if (connected_dp.empty()) {
        run_exec({"sudo", "-n", helper, "amdgpu-off", chosen_conn});
        std::filesystem::remove(edid_path, ec);
        return false;
    }

    virt_output_ = connected_dp;
    amdgpu_drm_conn_ = chosen_conn;
    amdgpu_edid_path_ = edid_path;
    backend_name_ = "AMDGPU-EDID";
    return true;
}

void X11VirtualDisplay::snapshot_physical_outputs(Display* dpy, Window root) {
    if (physical_snapshot_taken_ || !dpy) return;
    XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
    if (!res) res = XRRGetScreenResources(dpy, root);
    if (!res) return;

    RROutput primary_out = XRRGetOutputPrimary(dpy, root);
    saved_physical_.clear();
    std::vector<SavedPhysicalOutput> fallback_connected;
    for (int i = 0; i < res->noutput; ++i) {
        XRROutputInfo* oinfo = XRRGetOutputInfo(dpy, res, res->outputs[i]);
        if (!oinfo) continue;
        std::string nm = oinfo->name ? std::string(oinfo->name) : "";
        if (oinfo->connection == RR_Connected && !nm.empty() &&
            nm != virt_output_ && nm.rfind("Virtual", 0) != 0) {
            if (oinfo->crtc != None) {
                XRRCrtcInfo* cinfo = XRRGetCrtcInfo(dpy, res, oinfo->crtc);
                if (cinfo && cinfo->width > 0 && cinfo->height > 0) {
                    SavedPhysicalOutput sp;
                    sp.name = nm;
                    sp.x = cinfo->x;
                    sp.y = cinfo->y;
                    sp.crtc_w = static_cast<uint16_t>(cinfo->width);
                    sp.crtc_h = static_cast<uint16_t>(cinfo->height);
                    sp.is_primary = (res->outputs[i] == primary_out);
                    for (int m = 0; m < res->nmode; ++m) {
                        if (res->modes[m].id == cinfo->mode) {
                            sp.mode_w = static_cast<uint16_t>(res->modes[m].width);
                            sp.mode_h = static_cast<uint16_t>(res->modes[m].height);
                            if (res->modes[m].name) sp.mode_name = std::string(res->modes[m].name);
                            break;
                        }
                    }
                    if (sp.mode_name.empty()) {
                        sp.mode_name = std::to_string(sp.crtc_w) + "x" + std::to_string(sp.crtc_h);
                    }
                    saved_physical_.push_back(std::move(sp));
                }
                if (cinfo) XRRFreeCrtcInfo(cinfo);
            } else if (oinfo->nmode > 0) {
                // Recovery case: connected physical output currently --off
                SavedPhysicalOutput sp;
                sp.name = nm;
                sp.x = 0;
                sp.y = 0;
                sp.is_primary = (res->outputs[i] == primary_out);
                RRMode pref_id = oinfo->modes[0];
                for (int m = 0; m < res->nmode; ++m) {
                    if (res->modes[m].id == pref_id) {
                        sp.mode_w = static_cast<uint16_t>(res->modes[m].width);
                        sp.mode_h = static_cast<uint16_t>(res->modes[m].height);
                        sp.crtc_w = sp.mode_w;
                        sp.crtc_h = sp.mode_h;
                        if (res->modes[m].name) sp.mode_name = std::string(res->modes[m].name);
                        break;
                    }
                }
                if (sp.mode_name.empty() && sp.mode_w > 0 && sp.mode_h > 0) {
                    sp.mode_name = std::to_string(sp.mode_w) + "x" + std::to_string(sp.mode_h);
                }
                if (!sp.mode_name.empty()) {
                    fallback_connected.push_back(std::move(sp));
                }
            }
        }
        XRRFreeOutputInfo(oinfo);
    }
    XRRFreeScreenResources(res);
    if (saved_physical_.empty() && !fallback_connected.empty()) {
        saved_physical_ = std::move(fallback_connected);
    }
    if (!saved_physical_.empty()) {
        bool any_primary = false;
        for (const auto& sp : saved_physical_) {
            if (sp.is_primary) { any_primary = true; break; }
        }
        if (!any_primary) saved_physical_[0].is_primary = true;
    }
    physical_snapshot_taken_ = true;
}

bool X11VirtualDisplay::add_cvt_mode(Display* dpy, Window root,
                                     uint16_t w, uint16_t h, uint16_t hz,
                                     std::string& out_mode_name,
                                     uint16_t& out_actual_w, uint16_t& out_actual_h) {
    if (virt_output_.empty() || !is_safe_name(virt_output_)) return false;

    std::string mode_name = "ND_VIRT_" + std::to_string(w) + "x" + std::to_string(h) + "_" + std::to_string(hz);
    out_actual_w = w;
    out_actual_h = h;

    // Reuse if already attached to XRandR with identical name AND exact dimensions
    bool mode_exists = false;
    bool stale_mismatch = false;
    if (dpy) {
        XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
        if (res) {
            for (int m = 0; m < res->nmode; ++m) {
                if (res->modes[m].name && mode_name == res->modes[m].name) {
                    if (res->modes[m].width == w && res->modes[m].height == h) {
                        mode_exists = true;
                    } else {
                        stale_mismatch = true;
                    }
                    break;
                }
            }
            XRRFreeScreenResources(res);
        }
    }

    if (stale_mismatch) {
        run_exec({"xrandr", "--delmode", virt_output_, mode_name});
        run_exec({"xrandr", "--rmmode", mode_name});
    }

    if (!mode_exists) {
        // Primary path: exact even-pixel VESA CVT-RBv2 timings (avoids cvt's 8px rounding)
        CvtModeline cvt_m = compute_cvt_rb2_modeline(w, h, hz);
        char pclk_buf[32];
        std::snprintf(pclk_buf, sizeof(pclk_buf), "%.3f", cvt_m.pclk_mhz);
        std::vector<std::string> exact_args = {
            "xrandr", "--newmode", mode_name, pclk_buf,
            std::to_string(cvt_m.hdisplay), std::to_string(cvt_m.hsync_start),
            std::to_string(cvt_m.hsync_end), std::to_string(cvt_m.htotal),
            std::to_string(cvt_m.vdisplay), std::to_string(cvt_m.vsync_start),
            std::to_string(cvt_m.vsync_end), std::to_string(cvt_m.vtotal),
            "+hsync", "-vsync"
        };
        if (run_exec(exact_args) && run_exec({"xrandr", "--addmode", virt_output_, mode_name})) {
            created_modes_.push_back(mode_name);
            out_actual_w = cvt_m.hdisplay;
            out_actual_h = cvt_m.vdisplay;
            out_mode_name = mode_name;
            return true;
        }
        run_exec({"xrandr", "--delmode", virt_output_, mode_name});
        run_exec({"xrandr", "--rmmode", mode_name});

        // Fallback path: external `cvt` CLI (record its actual possibly rounded WxH for --fb)
        std::string cvt_out;
        bool ok = false;
        if (hz == 60 || hz == 120) {
            ok = run_exec({"cvt", "-r", std::to_string(w), std::to_string(h), std::to_string(hz)}, &cvt_out);
        }
        if (!ok || cvt_out.find("Modeline") == std::string::npos) {
            ok = run_exec({"cvt", std::to_string(w), std::to_string(h), std::to_string(hz)}, &cvt_out);
        }
        if (!ok) return false;

        std::string modeline;
        std::istringstream iss(cvt_out);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.find("Modeline") != std::string::npos) {
                modeline = line;
                break;
            }
        }
        if (modeline.empty()) return false;

        std::istringstream mss(modeline);
        std::string kw, orig_name;
        mss >> kw >> orig_name;
        std::vector<std::string> nm_args = {"xrandr", "--newmode", mode_name};
        std::vector<std::string> timings;
        std::string tok;
        while (mss >> tok) {
            nm_args.push_back(tok);
            timings.push_back(tok);
        }
        if (nm_args.size() < 12 || timings.size() < 9) return false;

        int parsed_w = std::atoi(timings[1].c_str());
        int parsed_h = std::atoi(timings[5].c_str());
        if (parsed_w > 0 && parsed_h > 0) {
            out_actual_w = static_cast<uint16_t>(parsed_w);
            out_actual_h = static_cast<uint16_t>(parsed_h);
        }

        if (!run_exec(nm_args)) return false;
        created_modes_.push_back(mode_name);
    }

    // Always ensure mode is bound to virt_output_
    if (!run_exec({"xrandr", "--addmode", virt_output_, mode_name})) {
        return false;
    }
    out_mode_name = mode_name;
    return true;
}

void X11VirtualDisplay::cleanup_old_modes(const std::string& keep_mode) {
    if (virt_output_.empty()) return;
    std::vector<std::string> remaining;
    for (const auto& m : created_modes_) {
        if (m == keep_mode) {
            remaining.push_back(m);
            continue;
        }
        run_exec({"xrandr", "--delmode", virt_output_, m});
        run_exec({"xrandr", "--rmmode", m});
    }
    created_modes_ = std::move(remaining);
}

bool X11VirtualDisplay::ensure(Display* dpy,
                               Window root,
                               uint16_t width,
                               uint16_t height,
                               uint16_t refresh_hz,
                               bool solo_mode,
                               RemoteDisplayInfo* out_info) {
    if (!dpy) return false;

    uint16_t target_w = width;
    uint16_t target_h = height;
    sanitize_stream_resolution(target_w, target_h);
    if (target_w == 0 || target_h == 0) {
        target_w = 1920;
        target_h = 1080;
    }
    uint16_t target_hz = static_cast<uint16_t>(std::clamp<int>(refresh_hz, 30, 120));

    if (virt_output_.empty()) {
        if (!ensure_vkms_output(dpy, root) &&
            !ensure_amdgpu_fallback_output(dpy, root, target_w, target_h, target_hz)) {
            return false;
        }
    }

    snapshot_physical_outputs(dpy, root);

    std::string mode_name;
    uint16_t actual_w = target_w;
    uint16_t actual_h = target_h;
    if (!add_cvt_mode(dpy, root, target_w, target_h, target_hz, mode_name, actual_w, actual_h)) {
        return false;
    }

    std::vector<std::string> args = {"xrandr"};
    uint32_t fb_w = actual_w;
    uint32_t fb_h = actual_h;
    int32_t virt_x = 0;

    if (solo_mode && !saved_physical_.empty()) {
        uint32_t mm_w = 0, mm_h = 0;
        calc_fbmm(fb_w, fb_h, mm_w, mm_h);
        args.push_back("--fb");
        args.push_back(std::to_string(fb_w) + "x" + std::to_string(fb_h));
        args.push_back("--fbmm");
        args.push_back(std::to_string(mm_w) + "x" + std::to_string(mm_h));
        args.push_back("--output");
        args.push_back(virt_output_);
        args.push_back("--mode");
        args.push_back(mode_name);
        args.push_back("--pos");
        args.push_back("0x0");
        args.push_back("--primary");
        args.push_back("--scale");
        args.push_back("1x1");
        for (const auto& p : saved_physical_) {
            if (!is_safe_name(p.name)) continue;
            args.push_back("--output");
            args.push_back(p.name);
            args.push_back("--off");
        }
    } else {
        // Extend mode: compute bounding box from physical outputs (or saved_physical_ if
        // transitioning from Solo -> Extend), re-enable saved physical if coming out of Solo,
        // and mark virtual output --primary so RaguOS desktop/menubar/dock render on it.
        int32_t max_right = 0;
        uint32_t max_phys_w = 0;
        uint32_t max_phys_h = 0;

        if (solo_active_ && !saved_physical_.empty()) {
            for (const auto& p : saved_physical_) {
                max_right = std::max<int32_t>(max_right, p.x + static_cast<int32_t>(p.crtc_w));
                max_phys_w = std::max<uint32_t>(max_phys_w, static_cast<uint32_t>(p.x) + std::max(p.mode_w, p.crtc_w));
                max_phys_h = std::max<uint32_t>(max_phys_h, static_cast<uint32_t>(p.y) + std::max(p.mode_h, p.crtc_h));
            }
        } else {
            XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
            if (res) {
                for (int i = 0; i < res->noutput; ++i) {
                    XRROutputInfo* oinfo = XRRGetOutputInfo(dpy, res, res->outputs[i]);
                    if (!oinfo) continue;
                    std::string nm = oinfo->name ? std::string(oinfo->name) : "";
                    if (oinfo->connection == RR_Connected && oinfo->crtc != None && nm != virt_output_) {
                        XRRCrtcInfo* cinfo = XRRGetCrtcInfo(dpy, res, oinfo->crtc);
                        if (cinfo && cinfo->width > 0 && cinfo->height > 0) {
                            uint32_t mw = cinfo->width;
                            uint32_t mh = cinfo->height;
                            for (int m = 0; m < res->nmode; ++m) {
                                if (res->modes[m].id == cinfo->mode) {
                                    mw = std::max<uint32_t>(mw, res->modes[m].width);
                                    mh = std::max<uint32_t>(mh, res->modes[m].height);
                                    break;
                                }
                            }
                            max_right = std::max<int32_t>(max_right, cinfo->x + static_cast<int32_t>(cinfo->width));
                            max_phys_w = std::max<uint32_t>(max_phys_w, static_cast<uint32_t>(cinfo->x) + mw);
                            max_phys_h = std::max<uint32_t>(max_phys_h, static_cast<uint32_t>(cinfo->y) + mh);
                        }
                        if (cinfo) XRRFreeCrtcInfo(cinfo);
                    }
                    XRRFreeOutputInfo(oinfo);
                }
                XRRFreeScreenResources(res);
            }
        }

        virt_x = max_right;
        fb_w = std::max<uint32_t>(max_phys_w, static_cast<uint32_t>(virt_x) + actual_w);
        fb_h = std::max<uint32_t>(max_phys_h, actual_h);
        uint32_t mm_w = 0, mm_h = 0;
        calc_fbmm(fb_w, fb_h, mm_w, mm_h);

        args.push_back("--fb");
        args.push_back(std::to_string(fb_w) + "x" + std::to_string(fb_h));
        args.push_back("--fbmm");
        args.push_back(std::to_string(mm_w) + "x" + std::to_string(mm_h));
        if (solo_active_ && !saved_physical_.empty()) {
            for (const auto& p : saved_physical_) {
                if (!is_safe_name(p.name)) continue;
                args.push_back("--output");
                args.push_back(p.name);
                args.push_back("--mode");
                args.push_back(p.mode_name);
                args.push_back("--pos");
                args.push_back(std::to_string(p.x) + "x" + std::to_string(p.y));
                args.push_back("--scale");
                args.push_back("1x1");
            }
        }
        args.push_back("--output");
        args.push_back(virt_output_);
        args.push_back("--mode");
        args.push_back(mode_name);
        args.push_back("--pos");
        args.push_back(std::to_string(virt_x) + "x0");
        args.push_back("--primary");
        args.push_back("--scale");
        args.push_back("1x1");
    }

    if (!run_exec(args)) {
        return false;
    }

    active_ = true;
    solo_active_ = solo_mode && !saved_physical_.empty();
    active_mode_ = mode_name;
    cleanup_old_modes(mode_name);

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    XSync(dpy, False);
    refresh_x11_compositor_and_shell();

    if (out_info) {
        out_info->index = 0;
        out_info->x = virt_x;
        out_info->y = 0;
        out_info->width = actual_w;
        out_info->height = actual_h;
        out_info->refresh_hz = target_hz;
        out_info->is_primary = 1;
        out_info->name = virt_output_;
    }
    return true;
}

void X11VirtualDisplay::destroy(Display* dpy, Window root) {
    if (!dpy || virt_output_.empty()) return;

    if (active_) {
        std::vector<std::string> args = {"xrandr"};
        uint32_t phys_fb_w = 0;
        uint32_t phys_fb_h = 0;

        if (solo_active_ && !saved_physical_.empty()) {
            for (const auto& p : saved_physical_) {
                phys_fb_w = std::max<uint32_t>(phys_fb_w, static_cast<uint32_t>(p.x) + std::max(p.mode_w, p.crtc_w));
                phys_fb_h = std::max<uint32_t>(phys_fb_h, static_cast<uint32_t>(p.y) + std::max(p.mode_h, p.crtc_h));
            }
            if (phys_fb_w == 0) phys_fb_w = 1920;
            if (phys_fb_h == 0) phys_fb_h = 1080;
            uint32_t mm_w = 0, mm_h = 0;
            calc_fbmm(phys_fb_w, phys_fb_h, mm_w, mm_h);
            args.push_back("--fb");
            args.push_back(std::to_string(phys_fb_w) + "x" + std::to_string(phys_fb_h));
            args.push_back("--fbmm");
            args.push_back(std::to_string(mm_w) + "x" + std::to_string(mm_h));
            for (const auto& p : saved_physical_) {
                if (!is_safe_name(p.name)) continue;
                args.push_back("--output");
                args.push_back(p.name);
                args.push_back("--mode");
                args.push_back(p.mode_name);
                args.push_back("--pos");
                args.push_back(std::to_string(p.x) + "x" + std::to_string(p.y));
                args.push_back("--scale");
                args.push_back("1x1");
                if (p.is_primary) args.push_back("--primary");
            }
            args.push_back("--output");
            args.push_back(virt_output_);
            args.push_back("--off");
        } else {
            // Recompute remaining active physical outputs' bounding box cleanly and restore --primary
            std::string restore_primary;
            for (const auto& p : saved_physical_) {
                if (p.is_primary && is_safe_name(p.name)) {
                    restore_primary = p.name;
                    break;
                }
            }
            if (restore_primary.empty() && !saved_physical_.empty() && is_safe_name(saved_physical_[0].name)) {
                restore_primary = saved_physical_[0].name;
            }
            XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
            if (res) {
                for (int i = 0; i < res->noutput; ++i) {
                    XRROutputInfo* oinfo = XRRGetOutputInfo(dpy, res, res->outputs[i]);
                    if (!oinfo) continue;
                    std::string nm = oinfo->name ? std::string(oinfo->name) : "";
                    if (oinfo->connection == RR_Connected && oinfo->crtc != None && nm != virt_output_) {
                        if (restore_primary.empty() && is_safe_name(nm)) restore_primary = nm;
                        XRRCrtcInfo* cinfo = XRRGetCrtcInfo(dpy, res, oinfo->crtc);
                        if (cinfo && cinfo->width > 0 && cinfo->height > 0) {
                            uint32_t mw = cinfo->width;
                            uint32_t mh = cinfo->height;
                            for (int m = 0; m < res->nmode; ++m) {
                                if (res->modes[m].id == cinfo->mode) {
                                    mw = std::max<uint32_t>(mw, res->modes[m].width);
                                    mh = std::max<uint32_t>(mh, res->modes[m].height);
                                    break;
                                }
                            }
                            phys_fb_w = std::max<uint32_t>(phys_fb_w, static_cast<uint32_t>(cinfo->x) + mw);
                            phys_fb_h = std::max<uint32_t>(phys_fb_h, static_cast<uint32_t>(cinfo->y) + mh);
                        }
                        if (cinfo) XRRFreeCrtcInfo(cinfo);
                    }
                    XRRFreeOutputInfo(oinfo);
                }
                XRRFreeScreenResources(res);
            }
            if (phys_fb_w > 0 && phys_fb_h > 0) {
                uint32_t mm_w = 0, mm_h = 0;
                calc_fbmm(phys_fb_w, phys_fb_h, mm_w, mm_h);
                args.push_back("--fb");
                args.push_back(std::to_string(phys_fb_w) + "x" + std::to_string(phys_fb_h));
                args.push_back("--fbmm");
                args.push_back(std::to_string(mm_w) + "x" + std::to_string(mm_h));
            }
            if (!restore_primary.empty()) {
                args.push_back("--output");
                args.push_back(restore_primary);
                args.push_back("--primary");
            }
            args.push_back("--output");
            args.push_back(virt_output_);
            args.push_back("--off");
        }

        run_exec(args);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        XSync(dpy, False);
        refresh_x11_compositor_and_shell();
    }

    cleanup_old_modes("");
    active_mode_.clear();

    if (!amdgpu_drm_conn_.empty()) {
        if (const char* helper = resolve_helper_path()) {
            run_exec({"sudo", "-n", helper, "amdgpu-off", amdgpu_drm_conn_});
        }
        std::error_code ec;
        if (!amdgpu_edid_path_.empty()) std::filesystem::remove(amdgpu_edid_path_, ec);
        amdgpu_drm_conn_.clear();
        amdgpu_edid_path_.clear();
        virt_output_.clear();
    }

    active_ = false;
    solo_active_ = false;
    physical_snapshot_taken_ = false;
    saved_physical_.clear();
}

} // namespace novadesk
