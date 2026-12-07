#include "win_mf_decoder.hpp"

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
#include <mfobjects.h>
#include <mftransform.h>
#include <mferror.h>
#include <strmif.h>
#include <codecapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace novadesk {

namespace {

constexpr GUID kAttrAvDecVideoAccelH264 = {
    0xf7db8a2f, 0x4f48, 0x4ee8, {0xae, 0x31, 0x8b, 0x6e, 0xbe, 0x55, 0x8a, 0xe2}};
constexpr GUID kMfSubTypeAv1Dec = {
    0x31305641u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

GUID mf_dec_subtype(VideoCodec c) {
    if (c == VideoCodec::AV1) return kMfSubTypeAv1Dec;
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

bool set_codec_bool(ICodecAPI* api, const GUID& key, bool value) {
    if (!api) return false;
    VARIANT var;
    VariantInit(&var);
    var.vt = VT_BOOL;
    var.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    HRESULT hr = api->SetValue(&key, &var);
    VariantClear(&var);
    if (SUCCEEDED(hr)) return true;

    VariantInit(&var);
    var.vt = VT_UI4;
    var.ulVal = value ? 1u : 0u;
    hr = api->SetValue(&key, &var);
    VariantClear(&var);
    return SUCCEEDED(hr);
}

} // namespace

struct WinMfDecoder::Impl {
    mutable std::mutex mu;
    bool mf_started = false;

    ComPtr<ID3D11Device> d3d_dev;
    ComPtr<ID3D11DeviceContext> d3d_ctx;
    ComPtr<IMFDXGIDeviceManager> dxgi_mgr;
    UINT dxgi_reset_token = 0;
    HANDLE dxgi_dev_handle = nullptr;
    bool using_d3d11 = false;

    ComPtr<ID3D11Texture2D> staging_tex;
    uint32_t staging_w = 0;
    uint32_t staging_h = 0;
    DXGI_FORMAT staging_fmt = DXGI_FORMAT_UNKNOWN;

    ComPtr<IMFTransform> mft;
    ComPtr<IMFMediaEventGenerator> event_gen;
    bool is_async = false;
    uint32_t pending_need_input = 0;

    DWORD in_id = 0;
    DWORD out_id = 0;
    bool mft_allocates_output = false;
    DWORD min_out_size = 0;

    static constexpr size_t kInputPoolSize = 4;
    std::vector<ComPtr<IMFMediaBuffer>> in_buf_pool;
    size_t in_pool_cursor = 0;

    ComPtr<IMFSample> reuse_out_sample;
    ComPtr<IMFMediaBuffer> reuse_out_buf;
    DWORD reuse_out_cap = 0;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t coded_w = 0;
    uint32_t coded_h = 0;
    uint32_t display_w = 0;
    uint32_t display_h = 0;
    uint32_t crop_x = 0;
    uint32_t crop_y = 0;
    uint32_t default_stride = 0;
    uint64_t frame_index = 0;
    VideoCodec codec = VideoCodec::H264;
    std::string decoder_name = "MediaFoundation";
    bool last_needed_more_input = false;

    void ensure_dxgi_manager_locked() {
        if (dxgi_mgr && d3d_dev && d3d_ctx && dxgi_dev_handle) return;
        release_d3d11_locked();

        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
        };
        UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                       levels, static_cast<UINT>(std::size(levels)),
                                       D3D11_SDK_VERSION, &d3d_dev, nullptr, &d3d_ctx);
        if (FAILED(hr) || !d3d_dev || !d3d_ctx) {
            d3d_ctx.Reset();
            d3d_dev.Reset();
            return;
        }

        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(d3d_dev.As(&mt)) && mt) {
            mt->SetMultithreadProtected(TRUE);
        }
        if (FAILED(MFCreateDXGIDeviceManager(&dxgi_reset_token, &dxgi_mgr)) || !dxgi_mgr) {
            release_d3d11_locked();
            return;
        }
        if (FAILED(dxgi_mgr->ResetDevice(d3d_dev.Get(), dxgi_reset_token)) ||
            FAILED(dxgi_mgr->OpenDeviceHandle(&dxgi_dev_handle)) || !dxgi_dev_handle) {
            release_d3d11_locked();
        }
    }

    void release_d3d11_locked() {
        staging_tex.Reset();
        staging_w = 0;
        staging_h = 0;
        staging_fmt = DXGI_FORMAT_UNKNOWN;
        if (dxgi_mgr && dxgi_dev_handle) {
            dxgi_mgr->CloseDeviceHandle(dxgi_dev_handle);
            dxgi_dev_handle = nullptr;
        }
        dxgi_mgr.Reset();
        dxgi_reset_token = 0;
        d3d_ctx.Reset();
        d3d_dev.Reset();
        using_d3d11 = false;
    }

    ComPtr<IMFMediaBuffer> acquire_input_buffer_locked(DWORD needed_bytes) {
        for (size_t probe = 0; probe < in_buf_pool.size(); ++probe) {
            size_t idx = (in_pool_cursor + probe) % in_buf_pool.size();
            IMFMediaBuffer* raw = in_buf_pool[idx].Get();
            if (!raw) continue;
            raw->AddRef();
            ULONG refs = raw->Release();
            DWORD max_len = 0;
            if (refs == 1 && SUCCEEDED(raw->GetMaxLength(&max_len)) && max_len >= needed_bytes) {
                in_pool_cursor = (idx + 1) % std::max<size_t>(1, in_buf_pool.size());
                return in_buf_pool[idx];
            }
        }
        DWORD alloc_bytes = std::max<DWORD>(needed_bytes, 64u * 1024u);
        ComPtr<IMFMediaBuffer> mbuf;
        if (FAILED(MFCreateMemoryBuffer(alloc_bytes, &mbuf)) || !mbuf) {
            return nullptr;
        }
        if (in_buf_pool.size() < kInputPoolSize) {
            in_buf_pool.push_back(mbuf);
            in_pool_cursor = 0;
        } else {
            in_buf_pool[in_pool_cursor] = mbuf;
            in_pool_cursor = (in_pool_cursor + 1) % kInputPoolSize;
        }
        return mbuf;
    }

    void cleanup_locked() {
        if (mft) {
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        }
        reuse_out_sample.Reset();
        reuse_out_buf.Reset();
        reuse_out_cap = 0;
        in_buf_pool.clear();
        in_pool_cursor = 0;
        staging_tex.Reset();
        staging_w = 0;
        staging_h = 0;
        staging_fmt = DXGI_FORMAT_UNKNOWN;
        using_d3d11 = false;
        event_gen.Reset();
        mft.Reset();
        is_async = false;
        pending_need_input = 0;
        mft_allocates_output = false;
        min_out_size = 0;
        width = 0;
        height = 0;
        coded_w = 0;
        coded_h = 0;
        display_w = 0;
        display_h = 0;
        crop_x = 0;
        crop_y = 0;
        default_stride = 0;
        last_needed_more_input = false;
    }

    void refresh_output_stream_info_locked() {
        if (!mft) return;
        MFT_OUTPUT_STREAM_INFO osi{};
        if (SUCCEEDED(mft->GetOutputStreamInfo(out_id, &osi))) {
            mft_allocates_output =
                (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            min_out_size = std::max<DWORD>(osi.cbSize, 1920u * 1080u * 3u / 2u);
        }
    }

    void read_output_dims_locked(IMFMediaType* mt) {
        if (!mt) return;
        UINT32 fw = 0, fh = 0;
        if (SUCCEEDED(MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &fw, &fh)) && fw > 0 && fh > 0) {
            coded_w = fw;
            coded_h = fh;
        }
        crop_x = 0;
        crop_y = 0;
        display_w = coded_w;
        display_h = coded_h;

        MFVideoArea area{};
        UINT32 blob_sz = 0;
        HRESULT hr_area = mt->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                      reinterpret_cast<UINT8*>(&area), sizeof(area), &blob_sz);
        if (FAILED(hr_area) || blob_sz < sizeof(area)) {
            hr_area = mt->GetBlob(MF_MT_GEOMETRIC_APERTURE,
                                  reinterpret_cast<UINT8*>(&area), sizeof(area), &blob_sz);
        }
        if (SUCCEEDED(hr_area) && blob_sz >= sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
            uint32_t ox = (area.OffsetX.value > 0) ? static_cast<uint32_t>(area.OffsetX.value) : 0u;
            uint32_t oy = (area.OffsetY.value > 0) ? static_cast<uint32_t>(area.OffsetY.value) : 0u;
            uint32_t aw = static_cast<uint32_t>(area.Area.cx) & ~1u;
            uint32_t ah = static_cast<uint32_t>(area.Area.cy) & ~1u;
            if (aw >= 2 && ah >= 2 && (coded_w == 0 || (ox + aw <= coded_w && oy + ah <= coded_h))) {
                crop_x = ox;
                crop_y = oy;
                display_w = aw;
                display_h = ah;
            }
        }
        width = display_w;
        height = display_h;

        UINT32 stride_u32 = 0;
        if (SUCCEEDED(mt->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride_u32))) {
            INT32 signed_stride = static_cast<INT32>(stride_u32);
            default_stride = static_cast<uint32_t>(signed_stride < 0 ? -signed_stride : signed_stride);
        } else if (coded_w > 0) {
            default_stride = coded_w;
        }
    }

    bool negotiate_nv12_output_locked() {
        if (!mft) return false;
        for (DWORD idx = 0;; ++idx) {
            ComPtr<IMFMediaType> avail;
            HRESULT hr = mft->GetOutputAvailableType(out_id, idx, &avail);
            if (FAILED(hr) || !avail) break;
            GUID sub{};
            if (SUCCEEDED(avail->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
                if (SUCCEEDED(mft->SetOutputType(out_id, avail.Get(), 0))) {
                    ComPtr<IMFMediaType> cur;
                    if (SUCCEEDED(mft->GetOutputCurrentType(out_id, &cur)) && cur) {
                        read_output_dims_locked(cur.Get());
                    } else {
                        read_output_dims_locked(avail.Get());
                    }
                    refresh_output_stream_info_locked();
                    return true;
                }
            }
        }
        return false;
    }

    bool try_activate_locked(IMFActivate* act, VideoCodec target_codec) {
        cleanup_locked();
        if (!act) return false;

        ComPtr<IMFTransform> cand;
        if (FAILED(act->ActivateObject(IID_PPV_ARGS(&cand))) || !cand) {
            return false;
        }

        std::string friendly;
        wchar_t* fname_w = nullptr;
        UINT32 fname_len = 0;
        if (SUCCEEDED(act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fname_w, &fname_len)) && fname_w) {
            friendly = wide_to_utf8(fname_w);
            CoTaskMemFree(fname_w);
        }
        if (friendly.empty()) {
            friendly = (target_codec == VideoCodec::AV1)
                           ? "MF-AV1-Dec"
                           : ((target_codec == VideoCodec::HEVC) ? "MF-HEVC-Dec" : "MF-H264-Dec");
        }

        bool async_flag = false;
        bool bound_d3d11 = false;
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

            // CRITICAL for CMSH264DecoderMFT / HEVC MFT: read from MFT attributes before SetInputType
            attrs->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE);
            attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
            if (target_codec == VideoCodec::H264) {
                attrs->SetUINT32(kAttrAvDecVideoAccelH264, TRUE);
            }

            UINT32 d3d11_aware = 0;
            if (SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3d11_aware)) && d3d11_aware != 0) {
                ensure_dxgi_manager_locked();
                if (dxgi_mgr) {
                    if (SUCCEEDED(cand->ProcessMessage(
                            MFT_MESSAGE_SET_D3D_MANAGER,
                            reinterpret_cast<ULONG_PTR>(dxgi_mgr.Get())))) {
                        bound_d3d11 = true;
                        friendly += " (D3D11)";
                    }
                }
            }
        }

        DWORD iid = 0, oid = 0;
        HRESULT hr = cand->GetStreamIDs(1, &iid, 1, &oid);
        if (hr == E_NOTIMPL) {
            iid = 0;
            oid = 0;
        } else if (FAILED(hr)) {
            if (bound_d3d11) cand->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
            cand.Reset();
            act->ShutdownObject();
            return false;
        }

        ComPtr<ICodecAPI> capi;
        if (SUCCEEDED(cand.As(&capi)) && capi) {
            set_codec_bool(capi.Get(), CODECAPI_AVLowLatencyMode, true);
        }

        const GUID in_subtype = mf_dec_subtype(target_codec);
        ComPtr<IMFMediaType> in_mt;
        if (FAILED(MFCreateMediaType(&in_mt)) || !in_mt) {
            if (bound_d3d11) cand->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
            cand.Reset();
            act->ShutdownObject();
            return false;
        }
        in_mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in_mt->SetGUID(MF_MT_SUBTYPE, in_subtype);
        in_mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(in_mt.Get(), MF_MT_FRAME_SIZE, 1920, 1080);

        if (FAILED(cand->SetInputType(iid, in_mt.Get(), 0))) {
            if (bound_d3d11) cand->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
            cand.Reset();
            act->ShutdownObject();
            return false;
        }

        mft = cand;
        event_gen = ev_gen;
        is_async = async_flag;
        using_d3d11 = bound_d3d11;
        pending_need_input = 0;
        in_id = iid;
        out_id = oid;
        decoder_name = friendly;

        // Try negotiating NV12 now; if MFT waits for SPS/PPS first, MF_E_TRANSFORM_STREAM_CHANGE handles it
        negotiate_nv12_output_locked();
        refresh_output_stream_info_locked();

        if (FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
            FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
            cleanup_locked();
            act->ShutdownObject();
            return false;
        }
        return true;
    }

    bool extract_nv12_sample_locked(IMFSample* sample, DecodedFrame& out_frame) {
        if (!sample) return false;

        if (coded_w == 0 || coded_h == 0) {
            ComPtr<IMFMediaType> cur_mt;
            if (SUCCEEDED(mft->GetOutputCurrentType(out_id, &cur_mt)) && cur_mt) {
                read_output_dims_locked(cur_mt.Get());
            }
        }
        if (width == 0 || height == 0) return false;

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->GetBufferByIndex(0, &buf)) || !buf) {
            if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) {
                return false;
            }
        }

        // Fast hardware DXVA D3D11 surface path
        ComPtr<IMFDXGIBuffer> dxgi_buf;
        if (using_d3d11 && dxgi_mgr && d3d_dev && d3d_ctx && dxgi_dev_handle &&
            SUCCEEDED(buf.As(&dxgi_buf)) && dxgi_buf) {
            ComPtr<ID3D11Texture2D> gpu_tex;
            UINT subres = 0;
            if (SUCCEEDED(dxgi_buf->GetResource(IID_PPV_ARGS(&gpu_tex))) && gpu_tex &&
                SUCCEEDED(dxgi_buf->GetSubresourceIndex(&subres))) {
                D3D11_TEXTURE2D_DESC td{};
                gpu_tex->GetDesc(&td);
                if (td.Width >= 2 && td.Height >= 2 &&
                    (td.Format == DXGI_FORMAT_NV12 || td.Format == DXGI_FORMAT_420_OPAQUE)) {
                    ComPtr<ID3D11Device> locked_dev;
                    if (SUCCEEDED(dxgi_mgr->LockDevice(dxgi_dev_handle, IID_PPV_ARGS(&locked_dev), TRUE))) {
                        bool copied = false;
                        if (!staging_tex || staging_w != td.Width || staging_h != td.Height ||
                            staging_fmt != td.Format) {
                            staging_tex.Reset();
                            D3D11_TEXTURE2D_DESC sd{};
                            sd.Width = td.Width;
                            sd.Height = td.Height;
                            sd.MipLevels = 1;
                            sd.ArraySize = 1;
                            sd.Format = td.Format;
                            sd.SampleDesc.Count = 1;
                            sd.Usage = D3D11_USAGE_STAGING;
                            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                            if (SUCCEEDED(d3d_dev->CreateTexture2D(&sd, nullptr, &staging_tex))) {
                                staging_w = td.Width;
                                staging_h = td.Height;
                                staging_fmt = td.Format;
                            }
                        }

                        if (staging_tex) {
                            d3d_ctx->CopySubresourceRegion(
                                staging_tex.Get(), 0, 0, 0, 0, gpu_tex.Get(), subres, nullptr);
                            D3D11_MAPPED_SUBRESOURCE mapped{};
                            if (SUCCEEDED(d3d_ctx->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)) &&
                                mapped.pData) {
                                uint32_t eff_w = (display_w > 0 && crop_x + display_w <= td.Width)
                                                     ? display_w
                                                     : td.Width;
                                uint32_t eff_h = (display_h > 0 && crop_y + display_h <= td.Height)
                                                     ? display_h
                                                     : td.Height;
                                eff_w &= ~1u;
                                eff_h &= ~1u;
                                uint32_t uv_h = eff_h / 2u;
                                uint32_t cx = crop_x & ~1u;
                                uint32_t cy = crop_y & ~1u;
                                if (eff_w >= 2 && uv_h >= 1 && mapped.RowPitch >= cx + eff_w) {
                                    out_frame.width = eff_w;
                                    out_frame.height = eff_h;
                                    out_frame.is_nv12 = true;
                                    out_frame.y_stride = eff_w;
                                    out_frame.u_stride = eff_w;
                                    out_frame.v_stride = 0;
                                    out_frame.y.resize(static_cast<size_t>(eff_w) * eff_h);
                                    out_frame.u.resize(static_cast<size_t>(eff_w) * uv_h);
                                    out_frame.v.clear();

                                    const auto* base = static_cast<const uint8_t*>(mapped.pData);
                                    const uint8_t* y_src = base + static_cast<size_t>(cy) * mapped.RowPitch + cx;
                                    const uint8_t* uv_src = base + static_cast<size_t>(td.Height + (cy / 2u)) * mapped.RowPitch + cx;
                                    for (uint32_t r = 0; r < eff_h; ++r) {
                                        std::memcpy(out_frame.y.data() + static_cast<size_t>(r) * eff_w,
                                                    y_src + static_cast<size_t>(r) * mapped.RowPitch, eff_w);
                                    }
                                    for (uint32_t r = 0; r < uv_h; ++r) {
                                        std::memcpy(out_frame.u.data() + static_cast<size_t>(r) * eff_w,
                                                    uv_src + static_cast<size_t>(r) * mapped.RowPitch, eff_w);
                                    }
                                    copied = true;
                                }
                                d3d_ctx->Unmap(staging_tex.Get(), 0);
                            }
                        }
                        dxgi_mgr->UnlockDevice(dxgi_dev_handle, FALSE);
                        if (copied) return true;
                    }
                }
            }
        }

        // Software / CPU memory buffer fallback (re-acquire contiguous if multi-buffer sample)
        DWORD buf_cnt = 1;
        if (SUCCEEDED(sample->GetBufferCount(&buf_cnt)) && buf_cnt > 1) {
            ComPtr<IMFMediaBuffer> contig;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&contig)) && contig) {
                buf = std::move(contig);
            }
        }

        const uint32_t ch = (coded_h >= height) ? coded_h : height;
        const uint32_t w = width & ~1u;
        const uint32_t h = height & ~1u;
        const uint32_t uv_h = h / 2u;
        const uint32_t cx = crop_x & ~1u;
        const uint32_t cy = crop_y & ~1u;
        if (w < 2 || uv_h == 0) return false;

        out_frame.width = w;
        out_frame.height = h;
        out_frame.is_nv12 = true;
        out_frame.y_stride = w;
        out_frame.u_stride = w;
        out_frame.v_stride = 0;
        out_frame.y.resize(static_cast<size_t>(w) * h);
        out_frame.u.resize(static_cast<size_t>(w) * uv_h);
        out_frame.v.clear();

        ComPtr<IMF2DBuffer> buf2d;
        if (SUCCEEDED(buf.As(&buf2d)) && buf2d) {
            BYTE* scan0 = nullptr;
            LONG pitch = 0;
            if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0) {
                if (pitch > 0) {
                    uint32_t abs_pitch = static_cast<uint32_t>(pitch);
                    const uint8_t* y_src = scan0 + static_cast<size_t>(cy) * abs_pitch + cx;
                    const uint8_t* uv_src = scan0 + static_cast<size_t>(ch + (cy / 2u)) * abs_pitch + cx;
                    for (uint32_t row = 0; row < h; ++row) {
                        std::memcpy(out_frame.y.data() + static_cast<size_t>(row) * w,
                                    y_src + static_cast<size_t>(row) * abs_pitch, w);
                    }
                    for (uint32_t row = 0; row < uv_h; ++row) {
                        std::memcpy(out_frame.u.data() + static_cast<size_t>(row) * w,
                                    uv_src + static_cast<size_t>(row) * abs_pitch, w);
                    }
                    buf2d->Unlock2D();
                    return true;
                }
                buf2d->Unlock2D();
            }
        }

        BYTE* raw = nullptr;
        DWORD cur_len = 0;
        if (FAILED(buf->Lock(&raw, nullptr, &cur_len)) || !raw) {
            return false;
        }
        uint32_t src_stride = (default_stride >= cx + w) ? default_stride : std::max(coded_w, cx + w);
        size_t needed = static_cast<size_t>(src_stride) * (static_cast<size_t>(ch) + (ch / 2u));
        if (cur_len < needed && cur_len >= static_cast<size_t>(w) * (static_cast<size_t>(h) + uv_h)) {
            src_stride = w;
            needed = static_cast<size_t>(w) * (static_cast<size_t>(h) + uv_h);
        }
        if (cur_len < needed) {
            buf->Unlock();
            return false;
        }

        uint32_t plane_h = (src_stride == w && cx == 0 && cy == 0 && ch > h &&
                            cur_len < static_cast<size_t>(src_stride) * (static_cast<size_t>(ch) + ch / 2u))
                               ? h
                               : ch;
        const uint8_t* y_src = raw + static_cast<size_t>(cy) * src_stride + cx;
        const uint8_t* uv_src = raw + static_cast<size_t>(plane_h + (cy / 2u)) * src_stride + cx;
        for (uint32_t row = 0; row < h; ++row) {
            std::memcpy(out_frame.y.data() + static_cast<size_t>(row) * w,
                        y_src + static_cast<size_t>(row) * src_stride, w);
        }
        for (uint32_t row = 0; row < uv_h; ++row) {
            std::memcpy(out_frame.u.data() + static_cast<size_t>(row) * w,
                        uv_src + static_cast<size_t>(row) * src_stride, w);
        }
        buf->Unlock();
        return true;
    }

    // Returns: 1 = decoded frame, 0 = need more input, 2 = stream change, -1 = error
    int process_one_output_locked(DecodedFrame& out_frame) {
        MFT_OUTPUT_DATA_BUFFER odb{};
        odb.dwStreamID = out_id;
        const bool client_provides_sample = !mft_allocates_output;

        if (client_provides_sample) {
            DWORD sz = (min_out_size > 0) ? min_out_size : (1920u * 1080u * 3u / 2u);
            if (coded_w > 0 && coded_h > 0) {
                sz = std::max<DWORD>(sz, coded_w * coded_h * 2u);
            }
            if (!reuse_out_sample || !reuse_out_buf || reuse_out_cap < sz) {
                reuse_out_sample.Reset();
                reuse_out_buf.Reset();
                reuse_out_cap = 0;
                if (FAILED(MFCreateSample(&reuse_out_sample)) || !reuse_out_sample) return -1;
                if (FAILED(MFCreateMemoryBuffer(sz, &reuse_out_buf)) || !reuse_out_buf) return -1;
                reuse_out_sample->AddBuffer(reuse_out_buf.Get());
                reuse_out_cap = sz;
            }
            reuse_out_buf->SetCurrentLength(0);
            odb.pSample = reuse_out_sample.Get();
        }

        DWORD status = 0;
        HRESULT hr = mft->ProcessOutput(0, 1, &odb, &status);
        if (odb.pEvents) {
            odb.pEvents->Release();
            odb.pEvents = nullptr;
        }

        ComPtr<IMFSample> out_sample;
        if (!client_provides_sample && odb.pSample) {
            out_sample.Attach(odb.pSample);
        } else if (odb.pSample) {
            out_sample = odb.pSample;
        }

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (!negotiate_nv12_output_locked()) return -1;
            return 2; // Stream format changed; caller should retry ProcessOutput
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            return 0;
        }
        if (FAILED(hr) || !out_sample) {
            return -1;
        }

        return extract_nv12_sample_locked(out_sample.Get(), out_frame) ? 1 : -1;
    }
};

WinMfDecoder::WinMfDecoder() : impl_(std::make_unique<Impl>()) {
    ensure_thread_com();
    if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
        impl_->mf_started = true;
    }
}

WinMfDecoder::~WinMfDecoder() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cleanup_locked();
    impl_->release_d3d11_locked();
    if (impl_->mf_started) {
        MFShutdown();
        impl_->mf_started = false;
    }
}

bool WinMfDecoder::init(VideoCodec codec) {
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

    impl_->codec = codec;
    impl_->frame_index = 0;

    const GUID in_subtype = mf_dec_subtype(codec);
    MFT_REGISTER_TYPE_INFO in_info{MFMediaType_Video, in_subtype};

    const UINT32 passes[2] = {
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
    };

    for (UINT32 flags : passes) {
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnumEx(
            MFT_CATEGORY_VIDEO_DECODER,
            flags,
            &in_info,
            nullptr,
            &activates,
            &count);
        if (FAILED(hr) || !activates || count == 0) {
            if (activates) CoTaskMemFree(activates);
            continue;
        }

        bool opened = false;
        for (UINT32 i = 0; i < count; ++i) {
            if (!opened && impl_->try_activate_locked(activates[i], codec)) {
                opened = true;
            }
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
        if (opened) {
            return true;
        }
    }
    return false;
}

std::string WinMfDecoder::name() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->decoder_name;
}

bool WinMfDecoder::last_decode_needed_more_input() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->last_needed_more_input;
}

bool WinMfDecoder::decode(const uint8_t* data, size_t len, DecodedFrame& out_frame) {
    ensure_thread_com();
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->last_needed_more_input = false;
    if (!impl_->mft || !data || len == 0) return false;

    DWORD byte_len = static_cast<DWORD>(len);
    ComPtr<IMFMediaBuffer> mbuf = impl_->acquire_input_buffer_locked(byte_len);
    if (!mbuf) {
        return false;
    }
    BYTE* dst = nullptr;
    if (FAILED(mbuf->Lock(&dst, nullptr, nullptr)) || !dst) {
        return false;
    }
    std::memcpy(dst, data, len);
    mbuf->Unlock();
    mbuf->SetCurrentLength(byte_len);

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample)) || !sample) {
        return false;
    }
    sample->AddBuffer(mbuf.Get());

    constexpr LONGLONG kDur100Ns = 166667;
    sample->SetSampleTime(static_cast<LONGLONG>(impl_->frame_index++) * kDur100Ns);
    sample->SetSampleDuration(kDur100Ns);

    bool got_frame = false;

    if (impl_->is_async && impl_->event_gen) {
        for (int wait_ev = 0; wait_ev < 32 && impl_->pending_need_input == 0; ++wait_ev) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(impl_->event_gen->GetEvent(0, &ev)) || !ev) return false;
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformNeedInput) {
                ++impl_->pending_need_input;
            } else if (met == METransformHaveOutput) {
                int rc = impl_->process_one_output_locked(out_frame);
                if (rc == 2) {
                    rc = impl_->process_one_output_locked(out_frame);
                }
                if (rc == 1) got_frame = true;
            } else if (met == METransformDrainComplete || met == MEError) {
                return false;
            }
        }
        if (impl_->pending_need_input == 0) {
            impl_->last_needed_more_input = true;
            return got_frame;
        }

        if (FAILED(impl_->mft->ProcessInput(impl_->in_id, sample.Get(), 0))) {
            return false;
        }
        --impl_->pending_need_input;

        for (int tries = 0; tries < 8; ++tries) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(impl_->event_gen->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev)) || !ev) {
                if (tries == 0 && !got_frame) {
                    // Async MFTs may take ~1-2ms to emit the first event after ProcessInput
                    if (FAILED(impl_->event_gen->GetEvent(0, &ev)) || !ev) break;
                } else {
                    break;
                }
            }
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformHaveOutput) {
                int rc = impl_->process_one_output_locked(out_frame);
                if (rc == 2) {
                    rc = impl_->process_one_output_locked(out_frame);
                }
                if (rc == 1) got_frame = true;
                break;
            }
            if (met == METransformNeedInput) {
                ++impl_->pending_need_input;
                if (!got_frame) impl_->last_needed_more_input = true;
                break;
            }
            if (met == METransformDrainComplete || met == MEError) {
                break;
            }
        }
        return got_frame;
    }

    HRESULT hr = impl_->mft->ProcessInput(impl_->in_id, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        for (int iter = 0; iter < 8; ++iter) {
            int rc = impl_->process_one_output_locked(out_frame);
            if (rc == 1) {
                got_frame = true;
                continue;
            }
            if (rc == 2) continue;
            break;
        }
        hr = impl_->mft->ProcessInput(impl_->in_id, sample.Get(), 0);
    }
    if (FAILED(hr)) {
        return got_frame;
    }

    bool saw_need_more_input = false;
    for (int iter = 0; iter < 16; ++iter) {
        int rc = impl_->process_one_output_locked(out_frame);
        if (rc == 1) {
            got_frame = true;
            continue;
        }
        if (rc == 2) {
            continue;
        }
        if (rc == 0) {
            saw_need_more_input = true;
        }
        break;
    }
    if (!got_frame && saw_need_more_input) {
        impl_->last_needed_more_input = true;
    }
    return got_frame;
}

} // namespace novadesk
