#include "win_dxgi_capture.hpp"
#include "../../core/session.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace novadesk {

namespace {

struct DisplayEntry {
    RemoteDisplayInfo info{};
    UINT adapter_idx = 0;
    UINT output_idx = 0;
    std::wstring device_name;
};

std::string wide_to_utf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

uint16_t query_refresh_hz(const wchar_t* dev_name) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsExW(dev_name, ENUM_CURRENT_SETTINGS, &dm, 0)) {
        if (dm.dmDisplayFrequency > 1 && dm.dmDisplayFrequency <= 1000) {
            return static_cast<uint16_t>(dm.dmDisplayFrequency);
        }
    }
    return 60;
}

inline uint8_t half_to_u8_srgb(uint16_t h) {
    // IEEE 754 binary16 -> [0, 255] clamped linear/scRGB approximation
    uint32_t sign = (h >> 15) & 0x1u;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    if (sign != 0) return 0;
    float val = 0.0f;
    if (exp == 0) {
        val = std::ldexp(static_cast<float>(mant), -24);
    } else if (exp == 31) {
        val = 1.0f;
    } else {
        val = std::ldexp(static_cast<float>(mant | 0x400u), static_cast<int>(exp) - 25);
    }
    val = std::clamp(val, 0.0f, 1.0f);
    // Approximate sRGB OETF (pow 1/2.2) for HDR desktop fallback
    float srgb = std::pow(val, 1.0f / 2.2f);
    return static_cast<uint8_t>(std::lround(srgb * 255.0f));
}

} // namespace

struct WinDxgiCapture::Impl {
    std::mutex mu;
    std::vector<DisplayEntry> displays;
    uint16_t selected_index = 0;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging;
    uint32_t staging_w = 0;
    uint32_t staging_h = 0;
    DXGI_FORMAT staging_fmt = DXGI_FORMAT_B8G8R8A8_UNORM;

    std::vector<uint8_t> frame_buf;
    std::vector<uint8_t> out_buf;
    uint32_t frame_w = 0;
    uint32_t frame_h = 0;
    uint64_t frame_ts_us = 0;
    bool has_cached_frame = false;

    std::vector<uint8_t> pointer_raw;
    std::vector<uint8_t> cursor_rgba;
    uint16_t cursor_w = 0;
    uint16_t cursor_h = 0;
    uint16_t cursor_hot_x = 0;
    uint16_t cursor_hot_y = 0;
    bool cursor_visible = true;
    uint32_t cursor_serial = 0;
    bool last_emitted_game_lock = false;

    bool privacy_mode = false;
    std::unordered_map<std::wstring, DEVMODEW> orig_modes;

    std::vector<RemoteDisplayInfo> refresh_displays_locked() {
        std::vector<DisplayEntry> found;
        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory) {
            UINT a_idx = 0;
            ComPtr<IDXGIAdapter1> adapter;
            while (factory->EnumAdapters1(a_idx, &adapter) != DXGI_ERROR_NOT_FOUND) {
                UINT o_idx = 0;
                ComPtr<IDXGIOutput> output;
                while (adapter->EnumOutputs(o_idx, &output) != DXGI_ERROR_NOT_FOUND) {
                    DXGI_OUTPUT_DESC desc{};
                    if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop) {
                        LONG w = desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
                        LONG h = desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;
                        if (w > 0 && h > 0) {
                            DisplayEntry entry;
                            entry.adapter_idx = a_idx;
                            entry.output_idx = o_idx;
                            entry.device_name = desc.DeviceName;
                            entry.info.index = static_cast<uint16_t>(found.size());
                            entry.info.x = static_cast<int32_t>(desc.DesktopCoordinates.left);
                            entry.info.y = static_cast<int32_t>(desc.DesktopCoordinates.top);
                            entry.info.width = static_cast<uint16_t>(w);
                            entry.info.height = static_cast<uint16_t>(h);
                            entry.info.is_primary = (entry.info.x == 0 && entry.info.y == 0) ? 1 : 0;
                            entry.info.refresh_hz = query_refresh_hz(desc.DeviceName);
                            entry.info.name = wide_to_utf8(desc.DeviceName);
                            if (entry.info.name.empty()) {
                                entry.info.name = "Display-" + std::to_string(entry.info.index + 1);
                            }
                            found.push_back(std::move(entry));
                        }
                    }
                    output.Reset();
                    ++o_idx;
                }
                adapter.Reset();
                ++a_idx;
            }
        }
        displays = std::move(found);
        std::vector<RemoteDisplayInfo> out;
        out.reserve(displays.size());
        for (const auto& d : displays) {
            out.push_back(d.info);
        }
        return out;
    }

    void release_duplication_locked() {
        duplication.Reset();
        staging.Reset();
        context.Reset();
        device.Reset();
        staging_w = 0;
        staging_h = 0;
    }

    bool init_duplication_locked() {
        release_duplication_locked();
        if (displays.empty()) {
            refresh_displays_locked();
        }
        if (displays.empty()) return false;
        if (selected_index >= displays.size()) {
            selected_index = 0;
        }
        const DisplayEntry& target = displays[selected_index];

        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
            return false;
        }

        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(target.adapter_idx, &adapter)) || !adapter) {
            return false;
        }

        ComPtr<IDXGIOutput> output;
        if (FAILED(adapter->EnumOutputs(target.output_idx, &output)) || !output) {
            return false;
        }

        ComPtr<IDXGIOutput1> output1;
        if (FAILED(output.As(&output1)) || !output1) {
            return false;
        }

        static constexpr D3D_FEATURE_LEVEL kLevels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };
        D3D_FEATURE_LEVEL chosen_fl = D3D_FEATURE_LEVEL_11_0;
        HRESULT hr = D3D11CreateDevice(
            adapter.Get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            kLevels,
            static_cast<UINT>(sizeof(kLevels) / sizeof(kLevels[0])),
            D3D11_SDK_VERSION,
            &device,
            &chosen_fl,
            &context);
        if (FAILED(hr) || !device || !context) {
            release_duplication_locked();
            return false;
        }

        hr = output1->DuplicateOutput(device.Get(), &duplication);
        if (FAILED(hr) || !duplication) {
            release_duplication_locked();
            return false;
        }

        DXGI_OUTDUPL_DESC dupl_desc{};
        duplication->GetDesc(&dupl_desc);
        if (dupl_desc.ModeDesc.Width == 0 || dupl_desc.ModeDesc.Height == 0) {
            release_duplication_locked();
            return false;
        }

        return ensure_staging_locked(
            dupl_desc.ModeDesc.Width,
            dupl_desc.ModeDesc.Height,
            dupl_desc.ModeDesc.Format != DXGI_FORMAT_UNKNOWN
                ? dupl_desc.ModeDesc.Format
                : DXGI_FORMAT_B8G8R8A8_UNORM);
    }

    bool ensure_staging_locked(uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
        if (staging && staging_w == w && staging_h == h && staging_fmt == fmt) {
            return true;
        }
        staging.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.SampleDesc.Quality = 0;
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        td.MiscFlags = 0;

        if (FAILED(device->CreateTexture2D(&td, nullptr, &staging)) || !staging) {
            return false;
        }
        staging_w = w;
        staging_h = h;
        staging_fmt = fmt;
        return true;
    }

    void update_cursor_locked(const DXGI_OUTDUPL_FRAME_INFO& fi) {
        if (fi.LastMouseUpdateTime.QuadPart == 0) return;

        bool new_vis = (fi.PointerPosition.Visible != FALSE);
        bool vis_changed = (new_vis != cursor_visible);
        cursor_visible = new_vis;

        if (fi.PointerShapeBufferSize > 0 && duplication) {
            pointer_raw.resize(fi.PointerShapeBufferSize);
            UINT req_size = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO sinfo{};
            HRESULT hr = duplication->GetFramePointerShape(
                fi.PointerShapeBufferSize,
                pointer_raw.data(),
                &req_size,
                &sinfo);
            if (SUCCEEDED(hr) && sinfo.Width > 0 && sinfo.Height > 0) {
                uint32_t cw = sinfo.Width;
                uint32_t ch = sinfo.Height;
                if (sinfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                    ch = sinfo.Height / 2;
                }
                if (cw > 0 && ch > 0 && cw <= 512 && ch <= 512) {
                    cursor_w = static_cast<uint16_t>(cw);
                    cursor_h = static_cast<uint16_t>(ch);
                    cursor_hot_x = static_cast<uint16_t>(std::clamp<LONG>(sinfo.HotSpot.x, 0, static_cast<LONG>(cw)));
                    cursor_hot_y = static_cast<uint16_t>(std::clamp<LONG>(sinfo.HotSpot.y, 0, static_cast<LONG>(ch)));
                    cursor_rgba.assign(static_cast<size_t>(cw) * ch * 4, 0);

                    if (sinfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
                        for (uint32_t y = 0; y < ch; ++y) {
                            size_t row_off = static_cast<size_t>(y) * sinfo.Pitch;
                            if (row_off + static_cast<size_t>(cw) * 4 > pointer_raw.size()) break;
                            const uint8_t* src = pointer_raw.data() + row_off;
                            uint8_t* dst = cursor_rgba.data() + static_cast<size_t>(y) * cw * 4;
                            for (uint32_t x = 0; x < cw; ++x) {
                                dst[x * 4 + 0] = src[x * 4 + 2]; // R
                                dst[x * 4 + 1] = src[x * 4 + 1]; // G
                                dst[x * 4 + 2] = src[x * 4 + 0]; // B
                                dst[x * 4 + 3] = src[x * 4 + 3]; // A
                            }
                        }
                    } else if (sinfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
                        for (uint32_t y = 0; y < ch; ++y) {
                            size_t row_off = static_cast<size_t>(y) * sinfo.Pitch;
                            if (row_off + static_cast<size_t>(cw) * 4 > pointer_raw.size()) break;
                            const uint8_t* src = pointer_raw.data() + row_off;
                            uint8_t* dst = cursor_rgba.data() + static_cast<size_t>(y) * cw * 4;
                            for (uint32_t x = 0; x < cw; ++x) {
                                uint8_t b = src[x * 4 + 0];
                                uint8_t g = src[x * 4 + 1];
                                uint8_t r = src[x * 4 + 2];
                                uint8_t mask = src[x * 4 + 3];
                                if (mask != 0) {
                                    // XOR pixel: RGB==0 means transparent, non-zero means visible XOR
                                    if (r == 0 && g == 0 && b == 0) {
                                        dst[x * 4 + 0] = 0;
                                        dst[x * 4 + 1] = 0;
                                        dst[x * 4 + 2] = 0;
                                        dst[x * 4 + 3] = 0;
                                    } else {
                                        dst[x * 4 + 0] = r;
                                        dst[x * 4 + 1] = g;
                                        dst[x * 4 + 2] = b;
                                        dst[x * 4 + 3] = 255;
                                    }
                                } else {
                                    dst[x * 4 + 0] = r;
                                    dst[x * 4 + 1] = g;
                                    dst[x * 4 + 2] = b;
                                    dst[x * 4 + 3] = 255;
                                }
                            }
                        }
                    } else if (sinfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                        for (uint32_t y = 0; y < ch; ++y) {
                            size_t and_off = static_cast<size_t>(y) * sinfo.Pitch;
                            size_t xor_off = static_cast<size_t>(y + ch) * sinfo.Pitch;
                            size_t row_bytes = (cw + 7u) / 8u;
                            if (xor_off + row_bytes > pointer_raw.size()) break;
                            const uint8_t* and_row = pointer_raw.data() + and_off;
                            const uint8_t* xor_row = pointer_raw.data() + xor_off;
                            uint8_t* dst = cursor_rgba.data() + static_cast<size_t>(y) * cw * 4;
                            for (uint32_t x = 0; x < cw; ++x) {
                                uint8_t bit_mask = static_cast<uint8_t>(0x80u >> (x & 7u));
                                bool and_bit = (and_row[x >> 3] & bit_mask) != 0;
                                bool xor_bit = (xor_row[x >> 3] & bit_mask) != 0;
                                if (!and_bit && !xor_bit) {
                                    // Black opaque
                                    dst[x * 4 + 0] = 0;
                                    dst[x * 4 + 1] = 0;
                                    dst[x * 4 + 2] = 0;
                                    dst[x * 4 + 3] = 255;
                                } else if (!and_bit && xor_bit) {
                                    // White opaque
                                    dst[x * 4 + 0] = 255;
                                    dst[x * 4 + 1] = 255;
                                    dst[x * 4 + 2] = 255;
                                    dst[x * 4 + 3] = 255;
                                } else if (and_bit && !xor_bit) {
                                    // Transparent
                                    dst[x * 4 + 0] = 0;
                                    dst[x * 4 + 1] = 0;
                                    dst[x * 4 + 2] = 0;
                                    dst[x * 4 + 3] = 0;
                                } else {
                                    // Inverted pixel (e.g. I-beam): render dark visible outline
                                    dst[x * 4 + 0] = 0;
                                    dst[x * 4 + 1] = 0;
                                    dst[x * 4 + 2] = 0;
                                    dst[x * 4 + 3] = 255;
                                }
                            }
                        }
                    }
                    ++cursor_serial;
                    if (cursor_serial == 0) cursor_serial = 1;
                    vis_changed = false;
                }
            }
        }
        if (vis_changed) {
            ++cursor_serial;
            if (cursor_serial == 0) cursor_serial = 1;
        }
    }

    void copy_staging_to_frame_locked(const D3D11_MAPPED_SUBRESOURCE& mapped, uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
        size_t dst_stride = static_cast<size_t>(w) * 4;
        frame_buf.resize(dst_stride * h);
        const uint8_t* src_base = static_cast<const uint8_t*>(mapped.pData);

        if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
            for (uint32_t y = 0; y < h; ++y) {
                const uint16_t* src = reinterpret_cast<const uint16_t*>(src_base + static_cast<size_t>(y) * mapped.RowPitch);
                uint8_t* dst = frame_buf.data() + static_cast<size_t>(y) * dst_stride;
                for (uint32_t x = 0; x < w; ++x) {
                    dst[x * 4 + 2] = half_to_u8_srgb(src[x * 4 + 0]); // R
                    dst[x * 4 + 1] = half_to_u8_srgb(src[x * 4 + 1]); // G
                    dst[x * 4 + 0] = half_to_u8_srgb(src[x * 4 + 2]); // B
                    dst[x * 4 + 3] = 255;
                }
            }
        } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
            for (uint32_t y = 0; y < h; ++y) {
                const uint32_t* src = reinterpret_cast<const uint32_t*>(src_base + static_cast<size_t>(y) * mapped.RowPitch);
                uint8_t* dst = frame_buf.data() + static_cast<size_t>(y) * dst_stride;
                for (uint32_t x = 0; x < w; ++x) {
                    uint32_t p = src[x];
                    dst[x * 4 + 2] = static_cast<uint8_t>((p & 0x3FFu) >> 2);         // R
                    dst[x * 4 + 1] = static_cast<uint8_t>(((p >> 10) & 0x3FFu) >> 2); // G
                    dst[x * 4 + 0] = static_cast<uint8_t>(((p >> 20) & 0x3FFu) >> 2); // B
                    dst[x * 4 + 3] = 255;
                }
            }
        } else {
            // DXGI_FORMAT_B8G8R8A8_UNORM (standard desktop format)
            if (mapped.RowPitch == dst_stride) {
                std::memcpy(frame_buf.data(), src_base, dst_stride * h);
            } else {
                size_t copy_bytes = std::min<size_t>(dst_stride, mapped.RowPitch);
                for (uint32_t y = 0; y < h; ++y) {
                    std::memcpy(frame_buf.data() + static_cast<size_t>(y) * dst_stride,
                                src_base + static_cast<size_t>(y) * mapped.RowPitch,
                                copy_bytes);
                }
            }
        }
        frame_w = w;
        frame_h = h;
        frame_ts_us = steady_now_us();
        has_cached_frame = true;
    }

    void restore_resolution_locked() {
        if (orig_modes.empty()) return;
        for (auto& kv : orig_modes) {
            DEVMODEW dm = kv.second;
            ChangeDisplaySettingsExW(kv.first.c_str(), &dm, nullptr, 0, nullptr);
        }
        orig_modes.clear();
        release_duplication_locked();
        has_cached_frame = false;
        refresh_displays_locked();
    }
};

WinDxgiCapture::WinDxgiCapture() : impl_(std::make_unique<Impl>()) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->refresh_displays_locked();
    if (!impl_->displays.empty()) {
        impl_->selected_index = 0;
    }
}

WinDxgiCapture::~WinDxgiCapture() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->restore_resolution_locked();
    impl_->release_duplication_locked();
}

std::vector<RemoteDisplayInfo> WinDxgiCapture::list_displays() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->refresh_displays_locked();
}

WinVddStatus WinDxgiCapture::query_vdd_status() {
    WinVddStatus st{};
    auto contains_ci = [](const std::string& hay, const char* needle) -> bool {
        std::string lo = hay;
        for (char& ch : lo) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return lo.find(needle) != std::string::npos;
    };

    std::vector<std::pair<std::string, std::string>> vdds; // {DeviceName, DeviceString}
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) == 0) continue;
        std::string dname = wide_to_utf8(dd.DeviceName);
        std::string dstr = wide_to_utf8(dd.DeviceString);
        if (contains_ci(dstr, "virtual display") ||
            contains_ci(dstr, "iddsampledriver") ||
            contains_ci(dstr, "mttvdd") ||
            contains_ci(dstr, "sudomaker") ||
            contains_ci(dstr, "parsec virtual") ||
            contains_ci(dstr, "mikethetech")) {
            vdds.emplace_back(dname, dstr);
        }
        dd.cb = sizeof(dd);
    }
    if (vdds.empty()) return st;

    st.detected = true;
    st.driver_name = vdds[0].second;
    WinDxgiCapture probe;
    auto disps = probe.list_displays();
    for (size_t i = 0; i < disps.size(); ++i) {
        if (disps[i].name == vdds[0].first) {
            st.display_index = static_cast<int>(i);
            break;
        }
    }
    return st;
}

bool WinDxgiCapture::select_virtual_display(bool prefer_virtual) {
    if (!prefer_virtual) return select_display(0);
    WinVddStatus vdd = query_vdd_status();
    if (vdd.detected && vdd.display_index >= 0) {
        return select_display(static_cast<uint16_t>(vdd.display_index));
    }
    return select_display(0);
}

bool WinDxgiCapture::select_display(uint16_t index) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->displays.empty()) {
        impl_->refresh_displays_locked();
    }
    if (impl_->displays.empty()) return false;
    if (index >= impl_->displays.size()) index = 0;
    if (index != impl_->selected_index || !impl_->duplication) {
        impl_->selected_index = index;
        impl_->has_cached_frame = false;
        impl_->release_duplication_locked();
    }
    return true;
}

bool WinDxgiCapture::capture_frame(CapturedFrame& out_frame) {
    std::lock_guard<std::mutex> lk(impl_->mu);

    if (impl_->privacy_mode) {
        uint32_t w = impl_->frame_w;
        uint32_t h = impl_->frame_h;
        if ((w == 0 || h == 0) && !impl_->displays.empty()) {
            uint16_t idx = (impl_->selected_index < impl_->displays.size()) ? impl_->selected_index : 0;
            w = impl_->displays[idx].info.width;
            h = impl_->displays[idx].info.height;
        }
        if (w == 0 || h == 0) {
            w = 1920;
            h = 1080;
        }
        size_t stride = static_cast<size_t>(w) * 4;
        impl_->out_buf.assign(stride * h, 0);
        for (size_t i = 3; i < impl_->out_buf.size(); i += 4) {
            impl_->out_buf[i] = 255;
        }
        out_frame.width = w;
        out_frame.height = h;
        out_frame.stride = static_cast<uint32_t>(stride);
        out_frame.capture_ts_us = steady_now_us();
        out_frame.bgra_data = impl_->out_buf.data();
        return true;
    }

    if (!impl_->duplication) {
        if (!impl_->init_duplication_locked()) {
            return false;
        }
    }

    auto emit_cached = [&]() -> bool {
        if (!impl_->has_cached_frame || impl_->frame_buf.empty()) return false;
        out_frame.width = impl_->frame_w;
        out_frame.height = impl_->frame_h;
        out_frame.stride = impl_->frame_w * 4;
        out_frame.capture_ts_us = steady_now_us();
        out_frame.bgra_data = impl_->frame_buf.data();
        return true;
    };

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!impl_->duplication && !impl_->init_duplication_locked()) {
            return emit_cached();
        }

        DXGI_OUTDUPL_FRAME_INFO fi{};
        ComPtr<IDXGIResource> res;
        UINT timeout_ms = impl_->has_cached_frame ? 0u : 16u;
        HRESULT hr = impl_->duplication->AcquireNextFrame(timeout_ms, &fi, &res);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            return emit_cached();
        }

        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            impl_->release_duplication_locked();
            continue;
        }

        if (FAILED(hr)) {
            return emit_cached();
        }

        // Frame is acquired — always call ReleaseFrame() before leaving this scope
        impl_->update_cursor_locked(fi);

        if (fi.LastPresentTime.QuadPart != 0 && res) {
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(res.As(&tex)) && tex) {
                D3D11_TEXTURE2D_DESC td{};
                tex->GetDesc(&td);
                if (td.Width > 0 && td.Height > 0 &&
                    impl_->ensure_staging_locked(td.Width, td.Height, td.Format)) {
                    impl_->context->CopyResource(impl_->staging.Get(), tex.Get());
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(impl_->context->Map(impl_->staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                        impl_->copy_staging_to_frame_locked(mapped, td.Width, td.Height, td.Format);
                        impl_->context->Unmap(impl_->staging.Get(), 0);
                    }
                }
            }
        }

        impl_->duplication->ReleaseFrame();
        return emit_cached();
    }

    return emit_cached();
}

bool WinDxgiCapture::query_cursor(CursorImage& out_cursor, uint32_t& last_serial) {
    std::lock_guard<std::mutex> lk(impl_->mu);

    // Only request Auto Game Mode (hot_x = 1) when the OS cursor is genuinely hidden
    // AND confined inside the display (FPS/3D game mouse lock), never on desktop/browser.
    CURSORINFO gci{};
    gci.cbSize = sizeof(gci);
    bool os_showing = (GetCursorInfo(&gci) != FALSE) && ((gci.flags & CURSOR_SHOWING) != 0);

    uint32_t disp_w = impl_->frame_w;
    uint32_t disp_h = impl_->frame_h;
    if ((disp_w == 0 || disp_h == 0) && !impl_->displays.empty()) {
        uint16_t idx = (impl_->selected_index < impl_->displays.size()) ? impl_->selected_index : 0;
        disp_w = impl_->displays[idx].info.width;
        disp_h = impl_->displays[idx].info.height;
    }
    if (disp_w == 0 || disp_h == 0) {
        disp_w = static_cast<uint32_t>(std::max(1, GetSystemMetrics(SM_CXSCREEN)));
        disp_h = static_cast<uint32_t>(std::max(1, GetSystemMetrics(SM_CYSCREEN)));
    }

    RECT clip{};
    bool has_clip = (GetClipCursor(&clip) != FALSE);
    bool cursor_confined = has_clip &&
                           (clip.right > clip.left) && (clip.bottom > clip.top) &&
                           ((clip.right - clip.left) < static_cast<LONG>(disp_w) - 8 ||
                            (clip.bottom - clip.top) < static_cast<LONG>(disp_h) - 8);
    bool want_game_lock = (!impl_->privacy_mode && !os_showing && cursor_confined);

    if (want_game_lock != impl_->last_emitted_game_lock) {
        ++impl_->cursor_serial;
        if (impl_->cursor_serial == 0) impl_->cursor_serial = 1;
    }

    if (impl_->cursor_serial == 0 || impl_->cursor_serial == last_serial) {
        return false;
    }
    last_serial = impl_->cursor_serial;
    out_cursor.serial = impl_->cursor_serial;

    if (want_game_lock) {
        out_cursor.width = 0;
        out_cursor.height = 0;
        out_cursor.hot_x = 1;
        out_cursor.hot_y = 0;
        out_cursor.visible = false;
        out_cursor.rgba.clear();
        impl_->last_emitted_game_lock = true;
        return true;
    }

    if (impl_->privacy_mode || !impl_->cursor_visible || impl_->cursor_rgba.empty()) {
        if (impl_->last_emitted_game_lock) {
            // Emit 1x1 transparent visible cursor once so clients immediately exit auto Game Mode
            out_cursor.width = 1;
            out_cursor.height = 1;
            out_cursor.hot_x = 0;
            out_cursor.hot_y = 0;
            out_cursor.visible = true;
            out_cursor.rgba = {0, 0, 0, 0};
        } else {
            out_cursor.width = 0;
            out_cursor.height = 0;
            out_cursor.hot_x = 0;
            out_cursor.hot_y = 0;
            out_cursor.visible = false;
            out_cursor.rgba.clear();
        }
        impl_->last_emitted_game_lock = false;
        return true;
    }

    out_cursor.width = impl_->cursor_w;
    out_cursor.height = impl_->cursor_h;
    out_cursor.hot_x = impl_->cursor_hot_x;
    out_cursor.hot_y = impl_->cursor_hot_y;
    out_cursor.visible = true;
    out_cursor.rgba = impl_->cursor_rgba;
    impl_->last_emitted_game_lock = false;
    return true;
}

void WinDxgiCapture::set_privacy_mode(bool enabled) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->privacy_mode != enabled) {
        impl_->privacy_mode = enabled;
        ++impl_->cursor_serial;
        if (impl_->cursor_serial == 0) impl_->cursor_serial = 1;
    }
}

bool WinDxgiCapture::set_resolution(uint16_t width, uint16_t height) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->displays.empty()) {
        impl_->refresh_displays_locked();
    }
    if (impl_->displays.empty()) return false;

    uint16_t target_w = width;
    uint16_t target_h = height;
    sanitize_stream_resolution(target_w, target_h);
    if (target_w == 0 || target_h == 0) return false;

    uint16_t idx = (impl_->selected_index < impl_->displays.size()) ? impl_->selected_index : 0;
    const std::wstring dev = impl_->displays[idx].device_name;
    if (dev.empty()) return false;

    DEVMODEW cur_dm{};
    cur_dm.dmSize = sizeof(cur_dm);
    if (!EnumDisplaySettingsExW(dev.c_str(), ENUM_CURRENT_SETTINGS, &cur_dm, 0)) {
        return false;
    }

    if (impl_->orig_modes.find(dev) == impl_->orig_modes.end()) {
        impl_->orig_modes[dev] = cur_dm;
    }

    if (cur_dm.dmPelsWidth == target_w && cur_dm.dmPelsHeight == target_h) {
        return true;
    }

    // Pick best matching enumerated mode (preferring exact resolution + current refresh rate,
    // then closest >= resolution / matching aspect ratio fallback for VDD / headless displays)
    DEVMODEW best_dm{};
    bool found_mode = false;
    DWORD best_hz_diff = 0xFFFFFFFFu;
    DEVMODEW fallback_dm{};
    bool found_fallback = false;
    uint64_t best_area_diff = ~0ULL;
    DEVMODEW enum_dm{};
    enum_dm.dmSize = sizeof(enum_dm);
    for (DWORD mode_idx = 0; EnumDisplaySettingsExW(dev.c_str(), mode_idx, &enum_dm, 0); ++mode_idx) {
        if (enum_dm.dmBitsPerPel >= 32) {
            if (enum_dm.dmPelsWidth == target_w && enum_dm.dmPelsHeight == target_h) {
                DWORD diff = (enum_dm.dmDisplayFrequency >= cur_dm.dmDisplayFrequency)
                                 ? (enum_dm.dmDisplayFrequency - cur_dm.dmDisplayFrequency)
                                 : (cur_dm.dmDisplayFrequency - enum_dm.dmDisplayFrequency);
                if (!found_mode || diff < best_hz_diff) {
                    best_dm = enum_dm;
                    best_hz_diff = diff;
                    found_mode = true;
                }
            } else if (!found_mode) {
                uint64_t aw = static_cast<uint64_t>(enum_dm.dmPelsWidth);
                uint64_t ah = static_cast<uint64_t>(enum_dm.dmPelsHeight);
                uint64_t dw = (aw > target_w) ? (aw - target_w) : (target_w - aw);
                uint64_t dh = (ah > target_h) ? (ah - target_h) : (target_h - ah);
                uint64_t score = dw * dw + dh * dh;
                if (!found_fallback || score < best_area_diff) {
                    best_area_diff = score;
                    fallback_dm = enum_dm;
                    found_fallback = true;
                }
            }
        }
        enum_dm.dmSize = sizeof(enum_dm);
    }

    DEVMODEW new_dm = found_mode ? best_dm : (found_fallback ? fallback_dm : cur_dm);
    new_dm.dmSize = sizeof(new_dm);
    if (found_mode || !found_fallback) {
        new_dm.dmPelsWidth = target_w;
        new_dm.dmPelsHeight = target_h;
    }
    new_dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    if ((found_mode ? best_dm.dmDisplayFrequency : new_dm.dmDisplayFrequency) > 1) {
        new_dm.dmFields |= DM_DISPLAYFREQUENCY;
    }

    LONG rc = ChangeDisplaySettingsExW(dev.c_str(), &new_dm, nullptr, CDS_FULLSCREEN, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        rc = ChangeDisplaySettingsExW(dev.c_str(), &new_dm, nullptr, 0, nullptr);
    }
    if (rc != DISP_CHANGE_SUCCESSFUL) {
        return false;
    }

    impl_->release_duplication_locked();
    impl_->has_cached_frame = false;
    impl_->refresh_displays_locked();
    return true;
}

void WinDxgiCapture::restore_resolution() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->restore_resolution_locked();
}

void WinDxgiCapture::end_session() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->privacy_mode = false;
    impl_->restore_resolution_locked();
    impl_->release_duplication_locked();
}

} // namespace novadesk
