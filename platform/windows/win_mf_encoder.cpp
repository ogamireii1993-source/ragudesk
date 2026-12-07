#include "win_mf_encoder.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <objbase.h>
#include <oleauto.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <strmif.h>
#include <codecapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace novadesk {

namespace {

constexpr GUID kMfSubTypeAv1 = {
    0x31305641u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

GUID mf_subtype_for_codec(VideoCodec c) {
    if (c == VideoCodec::AV1) return kMfSubTypeAv1;
    if (c == VideoCodec::HEVC) return MFVideoFormat_HEVC;
    return MFVideoFormat_H264;
}

struct ThreadComGuard {
    bool initialized = false;
    ThreadComGuard() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            initialized = true;
        }
    }
    ~ThreadComGuard() {
        if (initialized) {
            CoUninitialize();
        }
    }
};

void ensure_thread_com() {
    thread_local ThreadComGuard guard;
    (void)guard;
}

std::string wide_to_utf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

bool set_codec_u32(ICodecAPI* api, const GUID& key, UINT32 value) {
    if (!api) return false;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = value;
    HRESULT hr = api->SetValue(&key, &var);
    VariantClear(&var);
    return SUCCEEDED(hr);
}

bool set_codec_bool(ICodecAPI* api, const GUID& key, bool value) {
    if (!api) return false;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    HRESULT hr = api->SetValue(&key, &var);
    VariantClear(&var);
    if (SUCCEEDED(hr)) return true;
    return set_codec_u32(api, key, value ? 1u : 0u);
}

bool is_annexb_start_code(const uint8_t* p, size_t rem, size_t& sc_len) {
    if (rem >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) {
        sc_len = 4;
        return true;
    }
    if (rem >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1) {
        sc_len = 3;
        return true;
    }
    return false;
}

void scan_nals(const uint8_t* data, size_t len, VideoCodec codec,
               bool& out_has_idr, bool& out_has_params,
               std::vector<uint8_t>& out_extracted_params) {
    out_has_idr = false;
    out_has_params = false;
    out_extracted_params.clear();
    if (!data || len < 4) return;

    struct NalSpan {
        size_t sc_start;
        size_t hdr_off;
        size_t end_off;
    };
    std::vector<NalSpan> spans;

    size_t i = 0;
    while (i + 3 <= len) {
        size_t sc_len = 0;
        if (is_annexb_start_code(data + i, len - i, sc_len)) {
            if (!spans.empty()) {
                spans.back().end_off = i;
            }
            if (i + sc_len < len) {
                spans.push_back(NalSpan{i, i + sc_len, len});
            }
            i += sc_len;
        } else {
            ++i;
        }
    }

    for (const auto& s : spans) {
        if (s.hdr_off >= s.end_off) continue;
        uint8_t hdr = data[s.hdr_off];
        bool is_param = false;
        if (codec == VideoCodec::H264) {
            uint8_t ntype = hdr & 0x1Fu;
            if (ntype == 5) out_has_idr = true;
            if (ntype == 7 || ntype == 8) is_param = true;
        } else {
            uint8_t ntype = (hdr >> 1) & 0x3Fu;
            if (ntype == 19 || ntype == 20 || ntype == 21) out_has_idr = true;
            if (ntype == 32 || ntype == 33 || ntype == 34) is_param = true;
        }
        if (is_param) {
            out_has_params = true;
            out_extracted_params.insert(out_extracted_params.end(),
                                        data + s.sc_start, data + s.end_off);
        }
    }
}

void scan_av1_obus(const uint8_t* data, size_t len,
                   bool& out_has_keyframe, bool& out_has_seq_hdr) {
    out_has_keyframe = false;
    out_has_seq_hdr = false;
    if (!data || len < 2) return;

    size_t pos = 0;
    while (pos < len) {
        uint8_t hdr = data[pos++];
        if ((hdr & 0x80u) != 0) break; // forbidden bit must be 0
        uint8_t obu_type = (hdr >> 3) & 0x0Fu;
        bool has_ext = (hdr & 0x04u) != 0;
        bool has_size = (hdr & 0x02u) != 0;
        if (has_ext) {
            if (pos >= len) break;
            ++pos;
        }
        size_t payload_sz = len - pos;
        if (has_size) {
            uint64_t val = 0;
            bool ok = false;
            for (int b = 0; b < 8 && pos < len; ++b) {
                uint8_t byte = data[pos++];
                val |= static_cast<uint64_t>(byte & 0x7Fu) << (b * 7);
                if ((byte & 0x80u) == 0) {
                    ok = true;
                    break;
                }
            }
            if (!ok || val > (len - pos)) break;
            payload_sz = static_cast<size_t>(val);
        }
        if (obu_type == 1u) {
            out_has_seq_hdr = true;
        } else if ((obu_type == 3u || obu_type == 6u) && payload_sz >= 1u) {
            uint8_t b0 = data[pos];
            bool show_existing = (b0 & 0x80u) != 0;
            uint8_t frame_type = (b0 >> 5) & 0x03u;
            if (!show_existing && frame_type == 0u) {
                out_has_keyframe = true;
            }
        }
        pos += payload_sz;
    }
    if (out_has_seq_hdr) {
        out_has_keyframe = true;
    }
}

void bgra_to_nv12_bt709(const uint8_t* bgra, uint32_t src_stride,
                        uint32_t width, uint32_t height,
                        uint8_t* dst_nv12) {
    uint8_t* y_plane = dst_nv12;
    uint8_t* uv_plane = dst_nv12 + static_cast<size_t>(width) * height;

    for (uint32_t y = 0; y + 1 < height; y += 2) {
        const uint8_t* row0 = bgra + static_cast<size_t>(y) * src_stride;
        const uint8_t* row1 = row0 + src_stride;
        uint8_t* y_dst0 = y_plane + static_cast<size_t>(y) * width;
        uint8_t* y_dst1 = y_dst0 + width;
        uint8_t* uv_dst = uv_plane + static_cast<size_t>(y / 2) * width;

        for (uint32_t x = 0; x + 1 < width; x += 2) {
            const uint8_t* p00 = row0 + static_cast<size_t>(x) * 4u;
            const uint8_t* p01 = p00 + 4u;
            const uint8_t* p10 = row1 + static_cast<size_t>(x) * 4u;
            const uint8_t* p11 = p10 + 4u;

            y_dst0[x + 0] = static_cast<uint8_t>(((47 * p00[2] + 157 * p00[1] + 16 * p00[0] + 128) >> 8) + 16);
            y_dst0[x + 1] = static_cast<uint8_t>(((47 * p01[2] + 157 * p01[1] + 16 * p01[0] + 128) >> 8) + 16);
            y_dst1[x + 0] = static_cast<uint8_t>(((47 * p10[2] + 157 * p10[1] + 16 * p10[0] + 128) >> 8) + 16);
            y_dst1[x + 1] = static_cast<uint8_t>(((47 * p11[2] + 157 * p11[1] + 16 * p11[0] + 128) >> 8) + 16);

            int b = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
            int g = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
            int r = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
            uv_dst[x + 0] = static_cast<uint8_t>(((-26 * r - 86 * g + 112 * b + 128) >> 8) + 128);
            uv_dst[x + 1] = static_cast<uint8_t>(((112 * r - 102 * g - 10 * b + 128) >> 8) + 128);
        }
    }
}

void bgra_to_p010_bt709(const uint8_t* bgra, uint32_t src_stride,
                        uint32_t width, uint32_t height,
                        uint8_t* dst_p010) {
    auto* y_plane = reinterpret_cast<uint16_t*>(dst_p010);
    auto* uv_plane = reinterpret_cast<uint16_t*>(dst_p010 + static_cast<size_t>(width) * height * 2u);

    auto pack10 = [](int v8, int off) -> uint16_t {
        int c = std::clamp(v8, 0, 255);
        int v10 = (c << 2) | (c >> 6);
        (void)off;
        return static_cast<uint16_t>((v10 & 0x3FF) << 6);
    };
    (void)pack10;

    for (uint32_t y = 0; y + 1 < height; y += 2) {
        const uint8_t* row0 = bgra + static_cast<size_t>(y) * src_stride;
        const uint8_t* row1 = row0 + src_stride;
        uint16_t* y_dst0 = y_plane + static_cast<size_t>(y) * width;
        uint16_t* y_dst1 = y_dst0 + width;
        uint16_t* uv_dst = uv_plane + static_cast<size_t>(y / 2) * width;

        for (uint32_t x = 0; x + 1 < width; x += 2) {
            const uint8_t* p00 = row0 + static_cast<size_t>(x) * 4u;
            const uint8_t* p01 = p00 + 4u;
            const uint8_t* p10 = row1 + static_cast<size_t>(x) * 4u;
            const uint8_t* p11 = p10 + 4u;

            auto y10 = [](const uint8_t* p) -> uint16_t {
                int y8 = ((47 * p[2] + 157 * p[1] + 16 * p[0] + 128) >> 8) + 16;
                int v10 = std::clamp(y8 << 2, 64, 940);
                return static_cast<uint16_t>(v10 << 6);
            };
            y_dst0[x + 0] = y10(p00);
            y_dst0[x + 1] = y10(p01);
            y_dst1[x + 0] = y10(p10);
            y_dst1[x + 1] = y10(p11);

            int b = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
            int g = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
            int r = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
            int u8 = ((-26 * r - 86 * g + 112 * b + 128) >> 8) + 128;
            int v8 = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
            uv_dst[x + 0] = static_cast<uint16_t>(std::clamp(u8 << 2, 64, 960) << 6);
            uv_dst[x + 1] = static_cast<uint16_t>(std::clamp(v8 << 2, 64, 960) << 6);
        }
    }
}

} // namespace

struct WinMfEncoder::Impl {
    mutable std::mutex mu;
    bool mf_started = false;

    ComPtr<ID3D11Device> d3d_dev;
    ComPtr<IMFDXGIDeviceManager> dxgi_mgr;
    UINT dxgi_reset_token = 0;

    ComPtr<IMFTransform> mft;
    ComPtr<IMFMediaEventGenerator> event_gen;
    ComPtr<ICodecAPI> codec_api;
    bool is_async = false;
    uint32_t pending_need_input = 0;

    DWORD in_id = 0;
    DWORD out_id = 0;
    bool mft_allocates_output = false;
    DWORD min_out_size = 0;

    static constexpr size_t kInputPoolSize = 8;
    std::vector<ComPtr<IMFMediaBuffer>> in_buf_pool;
    DWORD in_pool_bytes = 0;
    size_t in_pool_cursor = 0;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 60;
    uint64_t frame_index = 0;
    VideoCodec codec = VideoCodec::H264;
    RateControlMode rc_mode = RateControlMode::CBR;
    bool intra_refresh = false;
    bool use_p010 = false;
    std::string encoder_name = "MediaFoundation";
    std::atomic<bool> force_idr{false};
    std::vector<uint8_t> cached_param_sets;

    void ensure_dxgi_manager_locked() {
        if (dxgi_mgr && d3d_dev) return;
        dxgi_mgr.Reset();
        d3d_dev.Reset();
        ComPtr<ID3D11DeviceContext> ctx;
        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
        };
        UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                       levels, static_cast<UINT>(std::size(levels)),
                                       D3D11_SDK_VERSION, &d3d_dev, nullptr, &ctx);
        if (FAILED(hr) || !d3d_dev) {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   levels, static_cast<UINT>(std::size(levels)),
                                   D3D11_SDK_VERSION, &d3d_dev, nullptr, &ctx);
        }
        if (FAILED(hr) || !d3d_dev) return;

        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(d3d_dev.As(&mt)) && mt) {
            mt->SetMultithreadProtected(TRUE);
        }
        if (FAILED(MFCreateDXGIDeviceManager(&dxgi_reset_token, &dxgi_mgr)) || !dxgi_mgr) {
            dxgi_mgr.Reset();
            d3d_dev.Reset();
            return;
        }
        if (FAILED(dxgi_mgr->ResetDevice(d3d_dev.Get(), dxgi_reset_token))) {
            dxgi_mgr.Reset();
            d3d_dev.Reset();
        }
    }

    ComPtr<IMFMediaBuffer> acquire_input_buffer_locked(DWORD needed_bytes) {
        if (in_pool_bytes != needed_bytes) {
            in_buf_pool.clear();
            in_pool_bytes = needed_bytes;
            in_pool_cursor = 0;
        }
        for (size_t probe = 0; probe < in_buf_pool.size(); ++probe) {
            size_t idx = (in_pool_cursor + probe) % in_buf_pool.size();
            IMFMediaBuffer* raw = in_buf_pool[idx].Get();
            if (!raw) continue;
            raw->AddRef();
            ULONG refs = raw->Release();
            if (refs == 1) {
                in_pool_cursor = (idx + 1) % std::max<size_t>(1, in_buf_pool.size());
                return in_buf_pool[idx];
            }
        }
        ComPtr<IMFMediaBuffer> mbuf;
        if (FAILED(MFCreateMemoryBuffer(needed_bytes, &mbuf)) || !mbuf) {
            return nullptr;
        }
        if (in_buf_pool.size() < kInputPoolSize) {
            in_buf_pool.push_back(mbuf);
            in_pool_cursor = 0;
        }
        return mbuf;
    }

    void cleanup_locked() {
        if (mft) {
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        }
        codec_api.Reset();
        event_gen.Reset();
        mft.Reset();
        is_async = false;
        pending_need_input = 0;
        mft_allocates_output = false;
        min_out_size = 0;
        in_buf_pool.clear();
        in_pool_bytes = 0;
        in_pool_cursor = 0;
        cached_param_sets.clear();
    }

    bool try_activate_and_open_locked(IMFActivate* act, uint32_t w, uint32_t h,
                                      uint32_t target_fps, uint32_t bitrate_kbps,
                                      VideoCodec target_codec, bool try_p010) {
        cleanup_locked();
        if (!act) return false;

        ComPtr<IMFTransform> cand;
        if (FAILED(act->ActivateObject(IID_PPV_ARGS(&cand))) || !cand) {
            return false;
        }

        // Read friendly name
        std::string friendly;
        wchar_t* fname_w = nullptr;
        UINT32 fname_len = 0;
        if (SUCCEEDED(act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fname_w, &fname_len)) && fname_w) {
            friendly = wide_to_utf8(fname_w);
            CoTaskMemFree(fname_w);
        }
        if (friendly.empty()) {
            friendly = (target_codec == VideoCodec::AV1)
                           ? "MF-AV1"
                           : ((target_codec == VideoCodec::HEVC) ? "MF-HEVC" : "MF-H264");
        }

        // Handle async MFT unlock & bind D3D11 DXGI device manager so HW encoders (NVENC/AMF/QSV) work
        bool async_flag = false;
        ComPtr<IMFMediaEventGenerator> ev_gen;
        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(cand->GetAttributes(&attrs)) && attrs) {
            UINT32 is_async_val = 0;
            if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &is_async_val)) && is_async_val != 0) {
                if (FAILED(attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE))) {
                    cand.Reset();
                    act->ShutdownObject();
                    return false;
                }
                if (FAILED(cand.As(&ev_gen)) || !ev_gen) {
                    cand.Reset();
                    act->ShutdownObject();
                    return false;
                }
                async_flag = true;
            }
            UINT32 d3d11_aware = 0;
            UINT32 d3d9_aware = 0;
            if ((SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3d11_aware)) && d3d11_aware != 0) ||
                (SUCCEEDED(attrs->GetUINT32(MF_SA_D3D_AWARE, &d3d9_aware)) && d3d9_aware != 0)) {
                ensure_dxgi_manager_locked();
                if (dxgi_mgr) {
                    cand->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                         reinterpret_cast<ULONG_PTR>(dxgi_mgr.Get()));
                }
            }
        }

        DWORD iid = 0;
        DWORD oid = 0;
        HRESULT hr = cand->GetStreamIDs(1, &iid, 1, &oid);
        if (hr == E_NOTIMPL) {
            iid = 0;
            oid = 0;
        } else if (FAILED(hr)) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }

        const GUID out_subtype = mf_subtype_for_codec(target_codec);

        ComPtr<IMFMediaType> out_mt;
        if (FAILED(MFCreateMediaType(&out_mt)) || !out_mt) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }
        out_mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out_mt->SetGUID(MF_MT_SUBTYPE, out_subtype);
        out_mt->SetUINT32(MF_MT_AVG_BITRATE, bitrate_kbps * 1000u);
        out_mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(out_mt.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(out_mt.Get(), MF_MT_FRAME_RATE, target_fps, 1);
        MFSetAttributeRatio(out_mt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (target_codec != VideoCodec::AV1) {
            UINT32 prof = static_cast<UINT32>(eAVEncH264VProfile_Main);
            if (target_codec == VideoCodec::HEVC) {
                prof = try_p010 ? static_cast<UINT32>(2) /* Main10 */
                                : static_cast<UINT32>(1) /* Main */;
            }
            out_mt->SetUINT32(MF_MT_MPEG2_PROFILE, prof);
        }

        if (FAILED(cand->SetOutputType(oid, out_mt.Get(), 0))) {
            // Retry without explicit profile in case driver rejects profile attribute
            out_mt->DeleteItem(MF_MT_MPEG2_PROFILE);
            if (FAILED(cand->SetOutputType(oid, out_mt.Get(), 0))) {
                cand.Reset();
                act->ShutdownObject();
                return false;
            }
        }

        const GUID in_subtype = try_p010 ? MFVideoFormat_P010 : MFVideoFormat_NV12;
        ComPtr<IMFMediaType> in_mt;
        if (FAILED(MFCreateMediaType(&in_mt)) || !in_mt) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }
        in_mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in_mt->SetGUID(MF_MT_SUBTYPE, in_subtype);
        in_mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(in_mt.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(in_mt.Get(), MF_MT_FRAME_RATE, target_fps, 1);
        MFSetAttributeRatio(in_mt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

        if (FAILED(cand->SetInputType(iid, in_mt.Get(), 0))) {
            // Negotiate via GetInputAvailableType for preferred subtype
            bool matched = false;
            for (DWORD idx = 0;; ++idx) {
                ComPtr<IMFMediaType> avail;
                if (FAILED(cand->GetInputAvailableType(iid, idx, &avail)) || !avail) break;
                GUID sub{};
                if (SUCCEEDED(avail->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == in_subtype) {
                    MFSetAttributeSize(avail.Get(), MF_MT_FRAME_SIZE, w, h);
                    MFSetAttributeRatio(avail.Get(), MF_MT_FRAME_RATE, target_fps, 1);
                    if (SUCCEEDED(cand->SetInputType(iid, avail.Get(), 0))) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched) {
                cand.Reset();
                act->ShutdownObject();
                return false;
            }
        }

        ComPtr<ICodecAPI> capi;
        if (SUCCEEDED(cand.As(&capi)) && capi) {
            set_codec_bool(capi.Get(), CODECAPI_AVLowLatencyMode, true);
            set_codec_u32(capi.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0u);
            set_codec_u32(capi.Get(), CODECAPI_AVEncCommonQualityVsSpeed, 0u);
            UINT32 mf_rc = static_cast<UINT32>(eAVEncCommonRateControlMode_CBR);
            if (rc_mode == RateControlMode::VBR) {
                mf_rc = static_cast<UINT32>(eAVEncCommonRateControlMode_PeakConstrainedVBR);
            } else if (rc_mode == RateControlMode::CQP) {
                mf_rc = static_cast<UINT32>(eAVEncCommonRateControlMode_Quality);
            }
            if (!set_codec_u32(capi.Get(), CODECAPI_AVEncCommonRateControlMode, mf_rc) &&
                rc_mode == RateControlMode::VBR) {
                set_codec_u32(capi.Get(), CODECAPI_AVEncCommonRateControlMode,
                              static_cast<UINT32>(eAVEncCommonRateControlMode_UnconstrainedVBR));
            }
            set_codec_u32(capi.Get(), CODECAPI_AVEncCommonMeanBitRate, bitrate_kbps * 1000u);
            UINT32 gop = intra_refresh ? std::max<UINT32>(1u, target_fps / 2u) : (target_fps * 4u);
            set_codec_u32(capi.Get(), CODECAPI_AVEncMPVGOPSize, gop);
        }

        if (FAILED(cand->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
            FAILED(cand->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }

        MFT_OUTPUT_STREAM_INFO osi{};
        if (FAILED(cand->GetOutputStreamInfo(oid, &osi))) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }

        mft = cand;
        event_gen = ev_gen;
        codec_api = capi;
        is_async = async_flag;
        pending_need_input = 0;
        in_id = iid;
        out_id = oid;
        mft_allocates_output =
            (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        min_out_size = std::max<DWORD>(osi.cbSize, w * h);
        encoder_name = friendly;
        use_p010 = try_p010;

        // Pre-cache sequence header if MFT exposes Annex-B extradata on output media type
        ComPtr<IMFMediaType> cur_out_mt;
        if (SUCCEEDED(mft->GetOutputCurrentType(out_id, &cur_out_mt)) && cur_out_mt) {
            UINT32 blob_sz = 0;
            if (SUCCEEDED(cur_out_mt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blob_sz)) && blob_sz >= 4) {
                std::vector<uint8_t> hdr(blob_sz);
                if (SUCCEEDED(cur_out_mt->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, hdr.data(), blob_sz, nullptr))) {
                    size_t dummy_sc = 0;
                    if (is_annexb_start_code(hdr.data(), hdr.size(), dummy_sc)) {
                        cached_param_sets = std::move(hdr);
                    }
                }
            }
        }
        return true;
    }

    bool init_codec_locked(uint32_t w, uint32_t h, uint32_t target_fps,
                           uint32_t bitrate_kbps, VideoCodec target_codec, bool prefer_hw,
                           bool want_p010) {
        const GUID out_subtype = mf_subtype_for_codec(target_codec);
        MFT_REGISTER_TYPE_INFO out_info{MFMediaType_Video, out_subtype};

        const UINT32 hw_flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
        const UINT32 sw_flags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;
        std::vector<UINT32> passes;
        if (prefer_hw) {
            passes.push_back(hw_flags);
        }
        passes.push_back(sw_flags);

        std::vector<bool> p010_modes;
        if (want_p010 && target_codec == VideoCodec::HEVC) {
            p010_modes.push_back(true);
        }
        p010_modes.push_back(false);

        for (bool try_p010 : p010_modes) {
            for (UINT32 flags : passes) {
                IMFActivate** activates = nullptr;
                UINT32 count = 0;
                HRESULT hr = MFTEnumEx(
                    MFT_CATEGORY_VIDEO_ENCODER,
                    flags,
                    nullptr,
                    &out_info,
                    &activates,
                    &count);
                if (FAILED(hr) || !activates || count == 0) {
                    if (activates) CoTaskMemFree(activates);
                    continue;
                }

                bool opened = false;
                for (UINT32 i = 0; i < count; ++i) {
                    if (!opened && try_activate_and_open_locked(activates[i], w, h, target_fps,
                                                                bitrate_kbps, target_codec, try_p010)) {
                        opened = true;
                    }
                    activates[i]->Release();
                }
                CoTaskMemFree(activates);
                if (opened) {
                    codec = target_codec;
                    return true;
                }
            }
        }
        return false;
    }

    bool drain_one_output_locked(std::vector<uint8_t>& out_bytes, bool& out_clean_point) {
        MFT_OUTPUT_DATA_BUFFER odb{};
        odb.dwStreamID = out_id;

        ComPtr<IMFSample> alloc_sample;
        if (!mft_allocates_output) {
            if (FAILED(MFCreateSample(&alloc_sample)) || !alloc_sample) return false;
            ComPtr<IMFMediaBuffer> mbuf;
            if (FAILED(MFCreateMemoryBuffer(min_out_size, &mbuf)) || !mbuf) return false;
            alloc_sample->AddBuffer(mbuf.Get());
            odb.pSample = alloc_sample.Get();
        }

        DWORD status = 0;
        HRESULT hr = mft->ProcessOutput(0, 1, &odb, &status);
        if (odb.pEvents) {
            odb.pEvents->Release();
            odb.pEvents = nullptr;
        }

        ComPtr<IMFSample> out_sample;
        if (mft_allocates_output && odb.pSample) {
            out_sample.Attach(odb.pSample);
        } else if (odb.pSample) {
            out_sample = odb.pSample;
        }

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            ComPtr<IMFMediaType> new_mt;
            if (SUCCEEDED(mft->GetOutputAvailableType(out_id, 0, &new_mt)) && new_mt) {
                mft->SetOutputType(out_id, new_mt.Get(), 0);
            }
            return false;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr) || !out_sample) {
            return false;
        }

        UINT32 clean_pt = 0;
        if (SUCCEEDED(out_sample->GetUINT32(MFSampleExtension_CleanPoint, &clean_pt)) && clean_pt != 0) {
            out_clean_point = true;
        }

        ComPtr<IMFMediaBuffer> contig;
        if (SUCCEEDED(out_sample->ConvertToContiguousBuffer(&contig)) && contig) {
            BYTE* ptr = nullptr;
            DWORD cur_len = 0;
            if (SUCCEEDED(contig->Lock(&ptr, nullptr, &cur_len)) && ptr && cur_len > 0) {
                out_bytes.insert(out_bytes.end(), ptr, ptr + cur_len);
                contig->Unlock();
            }
        }
        return !out_bytes.empty();
    }
};

WinMfEncoder::WinMfEncoder() : impl_(std::make_unique<Impl>()) {
    ensure_thread_com();
    if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
        impl_->mf_started = true;
    }
}

WinMfEncoder::~WinMfEncoder() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cleanup_locked();
    if (impl_->mf_started) {
        MFShutdown();
        impl_->mf_started = false;
    }
}

bool WinMfEncoder::init(uint32_t width, uint32_t height, uint32_t fps,
                        uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw) {
    VideoEncodeConfig cfg{};
    cfg.width = width;
    cfg.height = height;
    cfg.fps = fps;
    cfg.bitrate_kbps = bitrate_kbps;
    cfg.codec = codec;
    cfg.prefer_hw = prefer_hw;
    return init(cfg);
}

bool WinMfEncoder::init(const VideoEncodeConfig& cfg) {
    ensure_thread_com();
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cleanup_locked();

    if (!impl_->mf_started) {
        if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
            impl_->mf_started = true;
        } else {
            return false;
        }
    }

    uint32_t even_w = cfg.width & ~1u;
    uint32_t even_h = cfg.height & ~1u;
    if (even_w == 0 || even_h == 0) return false;

    uint32_t target_fps = (cfg.fps > 0) ? cfg.fps : 60u;
    uint32_t target_kbps = (cfg.bitrate_kbps > 0) ? cfg.bitrate_kbps : 8000u;

    impl_->width = even_w;
    impl_->height = even_h;
    impl_->fps = target_fps;
    impl_->rc_mode = cfg.rc_mode;
    impl_->intra_refresh = cfg.intra_refresh;
    impl_->use_p010 = false;
    impl_->frame_index = 0;
    impl_->force_idr = true;

    const bool want_p010 = (cfg.color_depth == ColorDepth::BIT10_HDR);
    const bool prefer_hw = cfg.prefer_hw && (cfg.backend_pref != EncoderBackendPref::SOFTWARE);

    if (impl_->init_codec_locked(even_w, even_h, target_fps, target_kbps, cfg.codec, prefer_hw, want_p010)) {
        return true;
    }
    if (cfg.codec == VideoCodec::AV1 &&
        impl_->init_codec_locked(even_w, even_h, target_fps, target_kbps, VideoCodec::HEVC, prefer_hw, want_p010)) {
        return true;
    }
    if (cfg.codec != VideoCodec::H264 &&
        impl_->init_codec_locked(even_w, even_h, target_fps, target_kbps, VideoCodec::H264, prefer_hw, false)) {
        return true;
    }
    impl_->cleanup_locked();
    return false;
}

void WinMfEncoder::force_keyframe() {
    impl_->force_idr = true;
}

bool WinMfEncoder::set_bitrate(uint32_t bitrate_kbps) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->codec_api) return false;
    uint32_t clamped = std::clamp<uint32_t>(bitrate_kbps, 1000u, 200000u);
    return set_codec_u32(impl_->codec_api.Get(), CODECAPI_AVEncCommonMeanBitRate, clamped * 1000u);
}

std::string WinMfEncoder::name() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->encoder_name;
}

VideoCodec WinMfEncoder::codec() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->codec;
}

bool WinMfEncoder::encode(const CapturedFrame& frame, EncodedPacket& out_pkt) {
    ensure_thread_com();
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->mft || !frame.bgra_data || frame.width < impl_->width || frame.height < impl_->height) {
        return false;
    }

    const DWORD in_bytes = impl_->use_p010
                               ? (impl_->width * impl_->height * 3u)
                               : (impl_->width * impl_->height * 3u / 2u);
    ComPtr<IMFMediaBuffer> in_mbuf = impl_->acquire_input_buffer_locked(in_bytes);
    if (!in_mbuf) {
        return false;
    }

    BYTE* dst = nullptr;
    if (FAILED(in_mbuf->Lock(&dst, nullptr, nullptr)) || !dst) {
        return false;
    }
    if (impl_->use_p010) {
        bgra_to_p010_bt709(frame.bgra_data, frame.stride, impl_->width, impl_->height, dst);
    } else {
        bgra_to_nv12_bt709(frame.bgra_data, frame.stride, impl_->width, impl_->height, dst);
    }
    in_mbuf->Unlock();
    in_mbuf->SetCurrentLength(in_bytes);

    ComPtr<IMFSample> in_sample;
    if (FAILED(MFCreateSample(&in_sample)) || !in_sample) {
        return false;
    }
    in_sample->AddBuffer(in_mbuf.Get());

    const LONGLONG dur_100ns = 10000000LL / static_cast<LONGLONG>(impl_->fps);
    const LONGLONG pts_100ns = static_cast<LONGLONG>(impl_->frame_index++) * dur_100ns;
    in_sample->SetSampleTime(pts_100ns);
    in_sample->SetSampleDuration(dur_100ns);

    if (impl_->force_idr.exchange(false) && impl_->codec_api) {
        set_codec_u32(impl_->codec_api.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1u);
    }

    std::vector<uint8_t> encoded_bytes;
    bool clean_point = false;

    if (impl_->is_async && impl_->event_gen) {
        std::vector<uint8_t> early_bytes;
        bool early_clean = false;

        while (impl_->pending_need_input == 0) {
            ComPtr<IMFMediaEvent> ev;
            HRESULT ehr = impl_->event_gen->GetEvent(0, &ev);
            if (FAILED(ehr) || !ev) return false;
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformNeedInput) {
                ++impl_->pending_need_input;
            } else if (met == METransformHaveOutput) {
                impl_->drain_one_output_locked(early_bytes, early_clean);
            } else if (met == METransformDrainComplete || met == MEError) {
                return false;
            }
        }

        if (FAILED(impl_->mft->ProcessInput(impl_->in_id, in_sample.Get(), 0))) {
            return false;
        }
        --impl_->pending_need_input;

        if (!early_bytes.empty()) {
            encoded_bytes = std::move(early_bytes);
            clean_point = early_clean;
        } else {
            for (;;) {
                ComPtr<IMFMediaEvent> ev;
                HRESULT ehr = impl_->event_gen->GetEvent(0, &ev);
                if (FAILED(ehr) || !ev) break;
                MediaEventType met = MEUnknown;
                ev->GetType(&met);
                if (met == METransformHaveOutput) {
                    impl_->drain_one_output_locked(encoded_bytes, clean_point);
                    break;
                }
                if (met == METransformNeedInput) {
                    ++impl_->pending_need_input;
                    break;
                }
                if (met == METransformDrainComplete || met == MEError) {
                    break;
                }
            }
        }

        // Non-blocking drain of any ready NeedInput/HaveOutput events so the next frame does not stall
        for (int k = 0; k < 4; ++k) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(impl_->event_gen->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev)) || !ev) break;
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformNeedInput) {
                ++impl_->pending_need_input;
            } else if (met == METransformHaveOutput) {
                impl_->drain_one_output_locked(encoded_bytes, clean_point);
            }
        }
    } else {
        HRESULT phr = impl_->mft->ProcessInput(impl_->in_id, in_sample.Get(), 0);
        if (FAILED(phr)) return false;

        for (;;) {
            bool got = impl_->drain_one_output_locked(encoded_bytes, clean_point);
            if (!got) break;
        }
    }

    if (encoded_bytes.empty()) {
        return false;
    }

    bool has_idr = false;
    bool has_params = false;
    std::vector<uint8_t> extracted_params;
    if (impl_->codec == VideoCodec::AV1) {
        scan_av1_obus(encoded_bytes.data(), encoded_bytes.size(), has_idr, has_params);
    } else {
        scan_nals(encoded_bytes.data(), encoded_bytes.size(), impl_->codec,
                  has_idr, has_params, extracted_params);
        if (!extracted_params.empty()) {
            impl_->cached_param_sets = std::move(extracted_params);
        }
    }

    bool is_key = clean_point || has_idr;
    out_pkt.is_keyframe = is_key;
    out_pkt.codec = impl_->codec;
    out_pkt.capture_ts_us = frame.capture_ts_us;

    if (impl_->codec != VideoCodec::AV1 && is_key && !has_params && !impl_->cached_param_sets.empty()) {
        out_pkt.data.clear();
        out_pkt.data.reserve(impl_->cached_param_sets.size() + encoded_bytes.size());
        out_pkt.data.insert(out_pkt.data.end(),
                            impl_->cached_param_sets.begin(), impl_->cached_param_sets.end());
        out_pkt.data.insert(out_pkt.data.end(), encoded_bytes.begin(), encoded_bytes.end());
    } else {
        out_pkt.data = std::move(encoded_bytes);
    }

    return !out_pkt.data.empty();
}

std::vector<WinEncoderProbeEntry> probe_win_mf_encoders() {
    ensure_thread_com();
    std::vector<WinEncoderProbeEntry> out;
    bool mf_ok = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
    const VideoCodec codecs[] = {VideoCodec::H264, VideoCodec::HEVC, VideoCodec::AV1};

    for (VideoCodec c : codecs) {
        const GUID out_subtype = mf_subtype_for_codec(c);
        MFT_REGISTER_TYPE_INFO out_info{MFMediaType_Video, out_subtype};
        struct Pass { UINT32 flags; bool hw; };
        const Pass passes[] = {
            {MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, true},
            {MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, false},
        };
        for (const auto& p : passes) {
            IMFActivate** acts = nullptr;
            UINT32 count = 0;
            if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, p.flags, nullptr, &out_info, &acts, &count)) &&
                acts && count > 0) {
                for (UINT32 i = 0; i < count; ++i) {
                    std::string fname;
                    wchar_t* fw = nullptr;
                    UINT32 flen = 0;
                    if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fw, &flen)) && fw) {
                        fname = wide_to_utf8(fw);
                        CoTaskMemFree(fw);
                    }
                    if (fname.empty()) fname = "MF-Encoder";
                    ComPtr<IMFTransform> mft;
                    bool ready = SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&mft))) && mft;
                    mft.Reset();
                    acts[i]->ShutdownObject();
                    acts[i]->Release();
                    out.push_back(WinEncoderProbeEntry{fname, c, p.hw, ready});
                }
                CoTaskMemFree(acts);
            }
        }
    }
    if (mf_ok) MFShutdown();
    return out;
}

bool probe_win_vulkan_runtime(std::string& out_info) {
    HMODULE vk = LoadLibraryW(L"vulkan-1.dll");
    if (!vk) {
        out_info = "vulkan-1.dll not present (Media Foundation / D3D11 active)";
        return false;
    }
    using PFN_vkEnumerateInstanceVersion = uint32_t(__stdcall*)(uint32_t*);
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        GetProcAddress(vk, "vkEnumerateInstanceVersion"));
    uint32_t api_ver = (1u << 22);
    bool ver_ok = (fn && fn(&api_ver) == 0);
    FreeLibrary(vk);

    if (ver_ok) {
        uint32_t maj = (api_ver >> 22) & 0x7Fu;
        uint32_t min = (api_ver >> 12) & 0x3FFu;
        uint32_t pat = api_ver & 0xFFFu;
        out_info = "vulkan-1.dll loaded (Vulkan " + std::to_string(maj) + "." +
                   std::to_string(min) + "." + std::to_string(pat) + ")";
    } else {
        out_info = "vulkan-1.dll loaded (Vulkan 1.0 runtime)";
    }
    return true;
}

} // namespace novadesk
