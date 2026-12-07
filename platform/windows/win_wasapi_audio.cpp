#include "win_wasapi_audio.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <avrt.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace novadesk {

namespace {

constexpr GUID kSubFormatPcm = {
    0x00000001u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID kSubFormatIeeeFloat = {
    0x00000003u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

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

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool contains_icase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return false;
    return to_lower_ascii(haystack).find(to_lower_ascii(needle)) != std::string::npos;
}

std::string read_prop_string(IPropertyStore* props, const PROPERTYKEY& key) {
    if (!props) return {};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::string out;
    if (SUCCEEDED(props->GetValue(key, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
        out = wide_to_utf8(pv.pwszVal);
    }
    PropVariantClear(&pv);
    return out;
}

WAVEFORMATEX make_pcm16_format(uint32_t sample_rate, uint16_t channels) {
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = channels;
    wfx.nSamplesPerSec = sample_rate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = static_cast<WORD>(channels * 2u);
    wfx.nAvgBytesPerSec = sample_rate * wfx.nBlockAlign;
    wfx.cbSize = 0;
    return wfx;
}

} // namespace

// ============================================================================
// WinWasapiCapture
// ============================================================================
struct WinWasapiCapture::Impl {
    std::atomic<bool> running{false};
    std::thread worker;

    uint32_t sample_rate = 48000;
    uint8_t channels = 2;

    std::mutex ring_mu;
    std::condition_variable ring_cv;
    std::vector<int16_t> ring;
    size_t ring_cap_frames = 0;
    size_t read_pos = 0;
    size_t write_pos = 0;
    size_t count_frames = 0;

    bool speakers_muted_active = false;
    BOOL prev_endpoint_mute = FALSE;

    void push_frames(const int16_t* pcm, size_t frames) {
        if (frames == 0 || ring_cap_frames == 0) return;
        std::lock_guard<std::mutex> lk(ring_mu);
        if (frames >= ring_cap_frames) {
            const int16_t* tail = pcm + (frames - ring_cap_frames) * channels;
            std::memcpy(ring.data(), tail, ring_cap_frames * channels * sizeof(int16_t));
            read_pos = 0;
            write_pos = 0;
            count_frames = ring_cap_frames;
        } else {
            size_t overflow = (count_frames + frames > ring_cap_frames)
                                  ? (count_frames + frames - ring_cap_frames)
                                  : 0;
            if (overflow > 0) {
                read_pos = (read_pos + overflow) % ring_cap_frames;
                count_frames -= overflow;
            }
            size_t first = std::min(frames, ring_cap_frames - write_pos);
            std::memcpy(ring.data() + write_pos * channels,
                        pcm,
                        first * channels * sizeof(int16_t));
            if (frames > first) {
                std::memcpy(ring.data(),
                            pcm + first * channels,
                            (frames - first) * channels * sizeof(int16_t));
            }
            write_pos = (write_pos + frames) % ring_cap_frames;
            count_frames += frames;
        }
        ring_cv.notify_one();
    }

    void capture_loop(ComPtr<IAudioClient> client, ComPtr<IAudioCaptureClient> cap_client) {
        ensure_thread_com();
        DWORD task_idx = 0;
        HANDLE avrt_handle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

        if (FAILED(client->Start())) {
            running = false;
            ring_cv.notify_all();
            if (avrt_handle) AvRevertMmThreadCharacteristics(avrt_handle);
            return;
        }

        std::vector<int16_t> silence;
        while (running.load(std::memory_order_relaxed)) {
            UINT32 packet_frames = 0;
            HRESULT hr = cap_client->GetNextPacketSize(&packet_frames);
            if (FAILED(hr)) {
                break;
            }
            if (packet_frames == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
                continue;
            }

            while (packet_frames > 0 && running.load(std::memory_order_relaxed)) {
                BYTE* data = nullptr;
                UINT32 num_frames = 0;
                DWORD flags = 0;
                hr = cap_client->GetBuffer(&data, &num_frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;

                if (num_frames > 0) {
                    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data) {
                        silence.assign(static_cast<size_t>(num_frames) * channels, 0);
                        push_frames(silence.data(), num_frames);
                    } else {
                        push_frames(reinterpret_cast<const int16_t*>(data), num_frames);
                    }
                }
                cap_client->ReleaseBuffer(num_frames);
                if (FAILED(cap_client->GetNextPacketSize(&packet_frames))) {
                    packet_frames = 0;
                }
            }
        }

        client->Stop();
        if (avrt_handle) {
            AvRevertMmThreadCharacteristics(avrt_handle);
        }
    }
};

WinWasapiCapture::WinWasapiCapture() : impl_(std::make_unique<Impl>()) {}

WinWasapiCapture::~WinWasapiCapture() {
    close();
}

bool WinWasapiCapture::init(uint32_t sample_rate, uint8_t channels) {
    close();
    ensure_thread_com();
    if (sample_rate == 0 || channels == 0) return false;

    impl_->sample_rate = sample_rate;
    impl_->channels = channels;

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator))) || !enumerator) {
        return false;
    }

    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
        return false;
    }

    ComPtr<IAudioClient> client;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(client.GetAddressOf()))) || !client) {
        return false;
    }

    WAVEFORMATEX wfx = make_pcm16_format(sample_rate, channels);
    const DWORD stream_flags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                               AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    const REFERENCE_TIME hns_buffer = 400000; // 40ms

    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, stream_flags, hns_buffer, 0, &wfx, nullptr);
    if (FAILED(hr)) {
        return false;
    }

    ComPtr<IAudioCaptureClient> cap_client;
    if (FAILED(client->GetService(IID_PPV_ARGS(&cap_client))) || !cap_client) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(impl_->ring_mu);
        impl_->ring_cap_frames = sample_rate / 5; // 200ms ring
        impl_->ring.assign(impl_->ring_cap_frames * channels, 0);
        impl_->read_pos = 0;
        impl_->write_pos = 0;
        impl_->count_frames = 0;
    }

    impl_->running = true;
    impl_->worker = std::thread([this, client, cap_client]() mutable {
        impl_->capture_loop(std::move(client), std::move(cap_client));
    });
    return true;
}

bool WinWasapiCapture::read_frames(int16_t* pcm_out, size_t frame_count) {
    if (!impl_ || !impl_->running.load(std::memory_order_relaxed) || !pcm_out || frame_count == 0) {
        return false;
    }

    std::unique_lock<std::mutex> lk(impl_->ring_mu);
    impl_->ring_cv.wait_for(lk, std::chrono::milliseconds(20), [&]() {
        return !impl_->running.load(std::memory_order_relaxed) || impl_->count_frames >= frame_count;
    });

    if (!impl_->running.load(std::memory_order_relaxed) || impl_->count_frames < frame_count) {
        return false;
    }

    size_t first = std::min(frame_count, impl_->ring_cap_frames - impl_->read_pos);
    std::memcpy(pcm_out,
                impl_->ring.data() + impl_->read_pos * impl_->channels,
                first * impl_->channels * sizeof(int16_t));
    if (frame_count > first) {
        std::memcpy(pcm_out + first * impl_->channels,
                    impl_->ring.data(),
                    (frame_count - first) * impl_->channels * sizeof(int16_t));
    }
    impl_->read_pos = (impl_->read_pos + frame_count) % impl_->ring_cap_frames;
    impl_->count_frames -= frame_count;
    return true;
}

void WinWasapiCapture::set_host_speakers_muted(bool muted) {
    if (!impl_) return;
    ensure_thread_com();
    if (muted == impl_->speakers_muted_active) return;

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator))) || !enumerator) {
        return;
    }
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
        return;
    }
    ComPtr<IAudioEndpointVolume> epv;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(epv.GetAddressOf()))) || !epv) {
        return;
    }

    if (muted) {
        BOOL cur = FALSE;
        if (SUCCEEDED(epv->GetMute(&cur))) {
            impl_->prev_endpoint_mute = cur;
        }
        if (SUCCEEDED(epv->SetMute(TRUE, nullptr))) {
            impl_->speakers_muted_active = true;
        }
    } else {
        epv->SetMute(impl_->prev_endpoint_mute, nullptr);
        impl_->speakers_muted_active = false;
    }
}

void WinWasapiCapture::close() {
    if (!impl_) return;
    if (impl_->speakers_muted_active) {
        set_host_speakers_muted(false);
    }
    impl_->running = false;
    impl_->ring_cv.notify_all();
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
}

// ============================================================================
// WinWasapiPlayback
// ============================================================================
struct WinWasapiPlayback::Impl {
    std::mutex mu;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 buffer_frames = 0;
    uint32_t sample_rate = 48000;
    uint8_t channels = 2;
    bool open = false;
};

WinWasapiPlayback::WinWasapiPlayback() : impl_(std::make_unique<Impl>()) {}

WinWasapiPlayback::~WinWasapiPlayback() {
    close();
}

bool WinWasapiPlayback::init(uint32_t sample_rate, uint8_t channels) {
    close();
    ensure_thread_com();
    if (sample_rate == 0 || channels == 0) return false;

    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->sample_rate = sample_rate;
    impl_->channels = channels;

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator))) || !enumerator) {
        return false;
    }

    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
        return false;
    }

    ComPtr<IAudioClient> client;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(client.GetAddressOf()))) || !client) {
        return false;
    }

    WAVEFORMATEX wfx = make_pcm16_format(sample_rate, channels);
    const DWORD stream_flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    const REFERENCE_TIME hns_buffer = 800000; // 80ms jitter-tolerant shared buffer

    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, stream_flags, hns_buffer, 0, &wfx, nullptr))) {
        return false;
    }

    UINT32 buf_frames = 0;
    if (FAILED(client->GetBufferSize(&buf_frames)) || buf_frames == 0) {
        return false;
    }

    ComPtr<IAudioRenderClient> render;
    if (FAILED(client->GetService(IID_PPV_ARGS(&render))) || !render) {
        return false;
    }

    if (FAILED(client->Start())) {
        return false;
    }

    impl_->client = std::move(client);
    impl_->render = std::move(render);
    impl_->buffer_frames = buf_frames;
    impl_->open = true;
    return true;
}

bool WinWasapiPlayback::write_frames(const int16_t* pcm_in, size_t frame_count) {
    ensure_thread_com();
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->open || !impl_->client || !impl_->render || !pcm_in || frame_count == 0) {
        return false;
    }

    UINT32 padding = 0;
    HRESULT hr = impl_->client->GetCurrentPadding(&padding);
    if (FAILED(hr)) return false;

    // Cap queued audio latency at ~60ms and never sleep inside the UDP receive thread.
    if (padding >= (impl_->buffer_frames * 3u) / 4u) {
        return true;
    }

    UINT32 avail = (impl_->buffer_frames > padding) ? (impl_->buffer_frames - padding) : 0;
    if (avail == 0) {
        return true;
    }

    UINT32 chunk = static_cast<UINT32>(std::min<size_t>(avail, frame_count));
    BYTE* dst = nullptr;
    hr = impl_->render->GetBuffer(chunk, &dst);
    if (FAILED(hr) || !dst) return false;

    std::memcpy(dst, pcm_in, static_cast<size_t>(chunk) * impl_->channels * sizeof(int16_t));
    impl_->render->ReleaseBuffer(chunk, 0);
    return true;
}

void WinWasapiPlayback::close() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->client) {
        impl_->client->Stop();
    }
    impl_->render.Reset();
    impl_->client.Reset();
    impl_->buffer_frames = 0;
    impl_->open = false;
}

// ============================================================================
// WinDualSenseHapticAudio
// ============================================================================
struct WinDualSenseHapticAudio::Impl {
    mutable std::mutex mu;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 buffer_frames = 0;
    bool use_float = true;
    bool open = false;
    std::string dev_name;
};

WinDualSenseHapticAudio::WinDualSenseHapticAudio() : impl_(std::make_unique<Impl>()) {}

WinDualSenseHapticAudio::~WinDualSenseHapticAudio() {
    close();
}

bool WinDualSenseHapticAudio::open(const std::string& preferred_hint) {
    close();
    ensure_thread_com();

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator))) || !enumerator) {
        return false;
    }

    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection)) || !collection) {
        return false;
    }

    UINT count = 0;
    if (FAILED(collection->GetCount(&count)) || count == 0) {
        return false;
    }

    struct Candidate {
        ComPtr<IMMDevice> device;
        std::string name;
        bool matches_hint = false;
    };
    std::vector<Candidate> candidates;

    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(collection->Item(i, &dev)) || !dev) continue;

        std::string dev_id;
        LPWSTR id_w = nullptr;
        if (SUCCEEDED(dev->GetId(&id_w)) && id_w) {
            dev_id = wide_to_utf8(id_w);
            CoTaskMemFree(id_w);
        }

        ComPtr<IPropertyStore> props;
        std::string friendly;
        std::string iface_name;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
            friendly = read_prop_string(props.Get(), PKEY_Device_FriendlyName);
            iface_name = read_prop_string(props.Get(), PKEY_DeviceInterface_FriendlyName);
        }

        const std::string combined = friendly + " | " + iface_name + " | " + dev_id;
        if (contains_icase(combined, "xbox")) {
            continue;
        }

        const bool is_dualsense =
            contains_icase(combined, "dualsense") ||
            contains_icase(combined, "wireless controller") ||
            contains_icase(combined, "vid_054c&pid_0ce6") ||
            contains_icase(combined, "vid_054c&pid_0df2");
        if (!is_dualsense) continue;

        Candidate c;
        c.device = std::move(dev);
        c.name = !friendly.empty() ? friendly : (!iface_name.empty() ? iface_name : dev_id);
        c.matches_hint = !preferred_hint.empty() && contains_icase(combined, preferred_hint);
        candidates.push_back(std::move(c));
    }

    if (candidates.empty()) {
        return false;
    }

    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.matches_hint && !b.matches_hint;
    });

    for (auto& cand : candidates) {
        ComPtr<IAudioClient> client;
        if (FAILED(cand.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                         reinterpret_cast<void**>(client.GetAddressOf()))) || !client) {
            continue;
        }

        const REFERENCE_TIME hns_buffer = 400000; // 40ms
        bool float_mode = true;
        bool initialized = false;

        {
            WAVEFORMATEX* mix = nullptr;
            HRESULT mix_hr = client->GetMixFormat(&mix);
            if (SUCCEEDED(mix_hr) && mix) {
                if (mix->nChannels == 4 && mix->nSamplesPerSec == 48000) {
                    bool native_float = false;
                    bool native_pcm16 = false;
                    if (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && mix->wBitsPerSample == 32) {
                        native_float = true;
                    } else if (mix->wFormatTag == WAVE_FORMAT_PCM && mix->wBitsPerSample == 16) {
                        native_pcm16 = true;
                    } else if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                               mix->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
                        const auto* wfex_mix = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix);
                        if (IsEqualGUID(wfex_mix->SubFormat, kSubFormatIeeeFloat) && mix->wBitsPerSample == 32) {
                            native_float = true;
                        } else if (IsEqualGUID(wfex_mix->SubFormat, kSubFormatPcm) && mix->wBitsPerSample == 16) {
                            native_pcm16 = true;
                        }
                    }

                    if (native_float || native_pcm16) {
                        if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, hns_buffer, 0,
                                                         mix, nullptr))) {
                            float_mode = native_float;
                            initialized = true;
                        }
                    }
                }
                CoTaskMemFree(mix);
            }
        }

        auto try_init = [&](bool float_fmt) -> bool {
            WAVEFORMATEXTENSIBLE wfex{};
            wfex.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
            wfex.Format.nChannels = 4;
            wfex.Format.nSamplesPerSec = 48000;
            wfex.Format.wBitsPerSample = float_fmt ? 32 : 16;
            wfex.Format.nBlockAlign = static_cast<WORD>(wfex.Format.nChannels * (wfex.Format.wBitsPerSample / 8));
            wfex.Format.nAvgBytesPerSec = wfex.Format.nSamplesPerSec * wfex.Format.nBlockAlign;
            wfex.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
            wfex.Samples.wValidBitsPerSample = wfex.Format.wBitsPerSample;
            wfex.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT |
                                 SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
            wfex.SubFormat = float_fmt ? kSubFormatIeeeFloat : kSubFormatPcm;

            const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            return SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, hns_buffer, 0,
                                                &wfex.Format, nullptr));
        };

        if (!initialized) {
            client.Reset();
            if (FAILED(cand.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                             reinterpret_cast<void**>(client.GetAddressOf()))) || !client) {
                continue;
            }
            if (try_init(true)) {
                float_mode = true;
                initialized = true;
            } else {
                client.Reset();
                if (FAILED(cand.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                 reinterpret_cast<void**>(client.GetAddressOf()))) || !client) {
                    continue;
                }
                if (try_init(false)) {
                    float_mode = false;
                    initialized = true;
                }
            }
        }

        if (!initialized) {
            continue;
        }

        UINT32 buf_frames = 0;
        ComPtr<IAudioRenderClient> render;
        if (FAILED(client->GetBufferSize(&buf_frames)) || buf_frames == 0 ||
            FAILED(client->GetService(IID_PPV_ARGS(&render))) || !render) {
            continue;
        }

        ComPtr<ISimpleAudioVolume> vol;
        if (SUCCEEDED(client->GetService(IID_PPV_ARGS(&vol))) && vol) {
            vol->SetMute(FALSE, nullptr);
            vol->SetMasterVolume(1.0f, nullptr);
        }

        if (FAILED(client->Start())) {
            continue;
        }

        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->client = std::move(client);
        impl_->render = std::move(render);
        impl_->buffer_frames = buf_frames;
        impl_->use_float = float_mode;
        impl_->dev_name = cand.name;
        impl_->open = true;
        return true;
    }

    return false;
}

bool WinDualSenseHapticAudio::write_frames_4ch(const int16_t* pcm_4ch, size_t frames) {
    ensure_thread_com();
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->open || !impl_->client || !impl_->render || !pcm_4ch || frames == 0) {
        return false;
    }

    UINT32 padding = 0;
    HRESULT hr = impl_->client->GetCurrentPadding(&padding);
    if (FAILED(hr)) {
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
            impl_->render.Reset();
            impl_->client.Reset();
            impl_->buffer_frames = 0;
            impl_->open = false;
        }
        return false;
    }
    UINT32 avail = (impl_->buffer_frames > padding) ? (impl_->buffer_frames - padding) : 0;
    if (avail == 0) {
        return true; // Real-time drop when buffer is saturated
    }

    UINT32 to_write = static_cast<UINT32>(std::min<size_t>(avail, frames));
    BYTE* dst = nullptr;
    hr = impl_->render->GetBuffer(to_write, &dst);
    if (FAILED(hr) || !dst) {
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
            impl_->render.Reset();
            impl_->client.Reset();
            impl_->buffer_frames = 0;
            impl_->open = false;
        }
        return false;
    }

    const size_t sample_count = static_cast<size_t>(to_write) * 4u;
    if (impl_->use_float) {
        float* fdst = reinterpret_cast<float*>(dst);
        for (size_t i = 0; i < sample_count; ++i) {
            fdst[i] = static_cast<float>(pcm_4ch[i]) / 32768.0f;
        }
    } else {
        std::memcpy(dst, pcm_4ch, sample_count * sizeof(int16_t));
    }

    impl_->render->ReleaseBuffer(to_write, 0);
    return true;
}

void WinDualSenseHapticAudio::close() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->client) {
        impl_->client->Stop();
    }
    impl_->render.Reset();
    impl_->client.Reset();
    impl_->buffer_frames = 0;
    impl_->dev_name.clear();
    impl_->open = false;
}

bool WinDualSenseHapticAudio::is_open() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->open;
}

std::string WinDualSenseHapticAudio::device_name() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->dev_name;
}

} // namespace novadesk
