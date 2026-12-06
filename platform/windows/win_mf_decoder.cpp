#include "win_mf_decoder.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace novadesk {

namespace {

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

    ComPtr<IMFTransform> mft;
    ComPtr<IMFMediaEventGenerator> event_gen;
    bool is_async = false;
    uint32_t pending_need_input = 0;

    DWORD in_id = 0;
    DWORD out_id = 0;
    bool mft_allocates_output = false;
    DWORD min_out_size = 0;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t default_stride = 0;
    uint64_t frame_index = 0;
    VideoCodec codec = VideoCodec::H264;
    std::string decoder_name = "MediaFoundation";

    void cleanup_locked() {
        if (mft) {
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        }
        event_gen.Reset();
        mft.Reset();
        is_async = false;
        pending_need_input = 0;
        mft_allocates_output = false;
        min_out_size = 0;
        width = 0;
        height = 0;
        default_stride = 0;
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
            width = fw;
            height = fh;
        }
        UINT32 stride_u32 = 0;
        if (SUCCEEDED(mt->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride_u32))) {
            INT32 signed_stride = static_cast<INT32>(stride_u32);
            default_stride = static_cast<uint32_t>(signed_stride < 0 ? -signed_stride : signed_stride);
        } else if (width > 0) {
            default_stride = width;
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
                    read_output_dims_locked(avail.Get());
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
            friendly = (target_codec == VideoCodec::HEVC) ? "MF-HEVC-Dec" : "MF-H264-Dec";
        }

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
        }

        DWORD iid = 0, oid = 0;
        HRESULT hr = cand->GetStreamIDs(1, &iid, 1, &oid);
        if (hr == E_NOTIMPL) {
            iid = 0;
            oid = 0;
        } else if (FAILED(hr)) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }

        ComPtr<ICodecAPI> capi;
        if (SUCCEEDED(cand.As(&capi)) && capi) {
            set_codec_bool(capi.Get(), CODECAPI_AVLowLatencyMode, true);
        }

        const GUID in_subtype = (target_codec == VideoCodec::HEVC)
                                    ? MFVideoFormat_HEVC
                                    : MFVideoFormat_H264;
        ComPtr<IMFMediaType> in_mt;
        if (FAILED(MFCreateMediaType(&in_mt)) || !in_mt) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }
        in_mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in_mt->SetGUID(MF_MT_SUBTYPE, in_subtype);
        in_mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(in_mt.Get(), MF_MT_FRAME_SIZE, 1920, 1080);

        if (FAILED(cand->SetInputType(iid, in_mt.Get(), 0))) {
            cand.Reset();
            act->ShutdownObject();
            return false;
        }

        mft = cand;
        event_gen = ev_gen;
        is_async = async_flag;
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

        if (width == 0 || height == 0) {
            ComPtr<IMFMediaType> cur_mt;
            if (SUCCEEDED(mft->GetOutputCurrentType(out_id, &cur_mt)) && cur_mt) {
                read_output_dims_locked(cur_mt.Get());
            }
        }
        if (width == 0 || height == 0) return false;

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) {
            if (FAILED(sample->GetBufferByIndex(0, &buf)) || !buf) {
                return false;
            }
        }

        uint32_t w = width;
        uint32_t h = height;
        uint32_t uv_h = h / 2u;
        if (uv_h == 0) return false;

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
                    const uint8_t* y_src = scan0;
                    const uint8_t* uv_src = scan0 + static_cast<size_t>(abs_pitch) * h;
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
        uint32_t src_stride = (default_stride >= w) ? default_stride : w;
        size_t needed = static_cast<size_t>(src_stride) * (static_cast<size_t>(h) + uv_h);
        if (cur_len < needed && cur_len >= static_cast<size_t>(w) * (static_cast<size_t>(h) + uv_h)) {
            src_stride = w;
            needed = static_cast<size_t>(w) * (static_cast<size_t>(h) + uv_h);
        }
        if (cur_len < needed) {
            buf->Unlock();
            return false;
        }

        const uint8_t* y_src = raw;
        const uint8_t* uv_src = raw + static_cast<size_t>(src_stride) * h;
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

    // Returns: 1 = decoded frame, 0 = need more input, -1 = error
    int process_one_output_locked(DecodedFrame& out_frame) {
        MFT_OUTPUT_DATA_BUFFER odb{};
        odb.dwStreamID = out_id;

        ComPtr<IMFSample> alloc_sample;
        if (!mft_allocates_output) {
            DWORD sz = (min_out_size > 0) ? min_out_size : (1920u * 1080u * 3u / 2u);
            if (width > 0 && height > 0) {
                sz = std::max<DWORD>(sz, width * height * 2u);
            }
            if (FAILED(MFCreateSample(&alloc_sample)) || !alloc_sample) return -1;
            ComPtr<IMFMediaBuffer> mbuf;
            if (FAILED(MFCreateMemoryBuffer(sz, &mbuf)) || !mbuf) return -1;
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

    const GUID in_subtype = (codec == VideoCodec::HEVC)
                                ? MFVideoFormat_HEVC
                                : MFVideoFormat_H264;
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

bool WinMfDecoder::decode(const uint8_t* data, size_t len, DecodedFrame& out_frame) {
    ensure_thread_com();
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->mft || !data || len == 0) return false;

    DWORD byte_len = static_cast<DWORD>(len);
    ComPtr<IMFMediaBuffer> mbuf;
    if (FAILED(MFCreateMemoryBuffer(byte_len, &mbuf)) || !mbuf) {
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
        while (impl_->pending_need_input == 0) {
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

        if (FAILED(impl_->mft->ProcessInput(impl_->in_id, sample.Get(), 0))) {
            return false;
        }
        --impl_->pending_need_input;

        for (int tries = 0; tries < 8; ++tries) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(impl_->event_gen->GetEvent(0, &ev)) || !ev) break;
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

    for (int iter = 0; iter < 16; ++iter) {
        int rc = impl_->process_one_output_locked(out_frame);
        if (rc == 1) {
            got_frame = true;
            continue;
        }
        if (rc == 2) {
            continue;
        }
        break;
    }
    return got_frame;
}

} // namespace novadesk
