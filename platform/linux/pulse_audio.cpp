#include "pulse_audio.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <pulse/error.h>

namespace novadesk {

namespace {

std::string run_pactl_capture(const std::string& cmd) {
    FILE* fp = popen(cmd.c_str(), "r");
    if (!fp) return {};
    std::string out;
    char buf[256]{};
    while (fgets(buf, sizeof(buf), fp)) {
        out += buf;
    }
    int rc = pclose(fp);
    (void)rc;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) {
        out.pop_back();
    }
    return out;
}

bool is_safe_pa_name(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (char c : s) {
        if (!std::isalnum(static_cast<unsigned char>(c)) &&
            c != '.' && c != '_' && c != '-' && c != ':' && c != '@') {
            return false;
        }
    }
    return true;
}

std::string detect_monitor_source() {
    std::string sink = run_pactl_capture("pactl get-default-sink 2>/dev/null");
    if (is_safe_pa_name(sink)) return sink + ".monitor";
    return "@DEFAULT_MONITOR@";
}

int pactl_load_module(const std::string& args) {
    std::string out = run_pactl_capture("pactl load-module " + args + " 2>/dev/null");
    if (out.empty()) return -1;
    int id = std::atoi(out.c_str());
    return (id > 0) ? id : -1;
}

void pactl_unload_module(int& id) {
    if (id > 0) {
        (void)run_pactl_capture("pactl unload-module " + std::to_string(id) + " 2>/dev/null");
        id = -1;
    }
}

std::vector<int> list_sink_inputs_for(int filter_sink_id = -1) {
    std::vector<int> ids;
    FILE* fp = popen("pactl list short sink-inputs 2>/dev/null", "r");
    if (!fp) return ids;
    char line[512]{};
    while (fgets(line, sizeof(line), fp)) {
        int input_id = -1;
        int sink_id = -1;
        if (std::sscanf(line, "%d %d", &input_id, &sink_id) >= 1 && input_id > 0) {
            if (filter_sink_id < 0 || sink_id == filter_sink_id) {
                ids.push_back(input_id);
            }
        }
    }
    pclose(fp);
    return ids;
}

int find_sink_index_by_name(const std::string& target) {
    FILE* fp = popen("pactl list short sinks 2>/dev/null", "r");
    if (!fp) return -1;
    char line[512]{};
    int found = -1;
    while (fgets(line, sizeof(line), fp)) {
        int idx = -1;
        char sname[256]{};
        if (std::sscanf(line, "%d %255s", &idx, sname) == 2 && target == sname) {
            found = idx;
            break;
        }
    }
    pclose(fp);
    return found;
}

} // namespace

PulseAudioCapture::~PulseAudioCapture() {
    close();
}

bool PulseAudioCapture::open_stream_locked(const char* source_name) {
    if (pa_) {
        pa_simple_free(pa_);
        pa_ = nullptr;
    }
    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = sample_rate_;
    ss.channels = channels_;

    // 10ms fragment size
    uint32_t frag_bytes = (sample_rate_ / 100) * channels_ * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = frag_bytes * 4;
    attr.fragsize = frag_bytes;
    attr.tlength = static_cast<uint32_t>(-1);
    attr.prebuf = static_cast<uint32_t>(-1);
    attr.minreq = static_cast<uint32_t>(-1);

    int err = 0;
    pa_ = pa_simple_new(nullptr, "RaguDesk", PA_STREAM_RECORD, source_name,
                        "Desktop Audio Capture", &ss, nullptr, &attr, &err);
    if (!pa_ && std::string(source_name) != "@DEFAULT_MONITOR@") {
        pa_ = pa_simple_new(nullptr, "RaguDesk", PA_STREAM_RECORD, "@DEFAULT_MONITOR@",
                            "Desktop Audio Capture", &ss, nullptr, &attr, &err);
    }
    return pa_ != nullptr;
}

bool PulseAudioCapture::init(uint32_t sample_rate, uint8_t channels) {
    close();
    std::lock_guard<std::mutex> lk(io_mu_);
    sample_rate_ = sample_rate;
    channels_ = channels;
    std::string src = detect_monitor_source();
    return open_stream_locked(src.c_str());
}

bool PulseAudioCapture::read_frames(int16_t* pcm_out, size_t frame_count) {
    std::lock_guard<std::mutex> lk(io_mu_);
    if (!pa_ || !pcm_out || frame_count == 0) return false;
    int err = 0;
    size_t bytes = frame_count * channels_ * sizeof(int16_t);
    return pa_simple_read(pa_, pcm_out, bytes, &err) >= 0;
}

void PulseAudioCapture::restore_mute_locked() {
    if (is_safe_pa_name(prev_default_sink_)) {
        (void)run_pactl_capture("pactl set-default-sink " + prev_default_sink_ + " 2>/dev/null");
        int silent_idx = find_sink_index_by_name("ragudesk_host_silent");
        std::vector<int> to_restore = moved_sink_inputs_;
        if (silent_idx >= 0) {
            for (int id : list_sink_inputs_for(silent_idx)) {
                if (std::find(to_restore.begin(), to_restore.end(), id) == to_restore.end()) {
                    to_restore.push_back(id);
                }
            }
        }
        for (int id : to_restore) {
            if (id > 0) {
                (void)run_pactl_capture("pactl move-sink-input " + std::to_string(id) + " " +
                                        prev_default_sink_ + " 2>/dev/null");
            }
        }
        prev_default_sink_.clear();
    }
    moved_sink_inputs_.clear();
    if (sink_mute_fallback_) {
        (void)run_pactl_capture("pactl set-sink-mute @DEFAULT_SINK@ 0 2>/dev/null");
        sink_mute_fallback_ = false;
    }
    pactl_unload_module(silent_module_id_);
    muted_.store(false, std::memory_order_relaxed);
}

void PulseAudioCapture::set_host_speakers_muted(bool muted) {
    std::lock_guard<std::mutex> lk(io_mu_);
    if (muted == muted_.load(std::memory_order_relaxed)) return;

    if (muted) {
        std::string cur = run_pactl_capture("pactl get-default-sink 2>/dev/null");
        if (is_safe_pa_name(cur) && cur != "ragudesk_host_silent") {
            prev_default_sink_ = cur;
        }
        silent_module_id_ = pactl_load_module(
            "module-null-sink sink_name=ragudesk_host_silent "
            "sink_properties=device.description=RaguDesk_Silent_Host");
        if (silent_module_id_ > 0) {
            (void)run_pactl_capture("pactl set-default-sink ragudesk_host_silent 2>/dev/null");
            moved_sink_inputs_ = list_sink_inputs_for(-1);
            for (int id : moved_sink_inputs_) {
                (void)run_pactl_capture("pactl move-sink-input " + std::to_string(id) +
                                        " ragudesk_host_silent 2>/dev/null");
            }
            if (pa_) open_stream_locked("ragudesk_host_silent.monitor");
            muted_.store(true, std::memory_order_relaxed);
        } else {
            (void)run_pactl_capture("pactl set-sink-mute @DEFAULT_SINK@ 1 2>/dev/null");
            sink_mute_fallback_ = true;
            muted_.store(true, std::memory_order_relaxed);
        }
    } else {
        restore_mute_locked();
        if (pa_) {
            std::string src = detect_monitor_source();
            open_stream_locked(src.c_str());
        }
    }
}

void PulseAudioCapture::close() {
    std::lock_guard<std::mutex> lk(io_mu_);
    restore_mute_locked();
    if (pa_) {
        pa_simple_free(pa_);
        pa_ = nullptr;
    }
}

// ============================================================================
// PulseVirtualMicSink
// ============================================================================
PulseVirtualMicSink::~PulseVirtualMicSink() {
    close();
}

bool PulseVirtualMicSink::init(uint32_t sample_rate, uint8_t channels) {
    close();
    std::lock_guard<std::mutex> lk(mu_);
    channels_ = channels ? channels : 1;

    null_sink_mod_ = pactl_load_module(
        "module-null-sink sink_name=ragudesk_mic_sink "
        "sink_properties=device.description=RaguDesk_Mic_Bus");
    if (null_sink_mod_ <= 0) {
        return false;
    }

    remap_src_mod_ = pactl_load_module(
        "module-remap-source master=ragudesk_mic_sink.monitor "
        "source_name=ragudesk_virtual_mic "
        "source_properties=device.description=RaguDesk_Virtual_Microphone");
    if (remap_src_mod_ <= 0) {
        pactl_unload_module(null_sink_mod_);
        return false;
    }

    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = sample_rate;
    ss.channels = channels_;

    uint32_t chunk_bytes = (sample_rate / 100) * channels_ * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = chunk_bytes * 6;
    attr.tlength = chunk_bytes * 2;
    attr.prebuf = chunk_bytes;
    attr.minreq = chunk_bytes;
    attr.fragsize = static_cast<uint32_t>(-1);

    int err = 0;
    pa_ = pa_simple_new(nullptr, "RaguDesk", PA_STREAM_PLAYBACK, "ragudesk_mic_sink",
                        "Remote Microphone Inject", &ss, nullptr, &attr, &err);
    if (!pa_) {
        pactl_unload_module(remap_src_mod_);
        pactl_unload_module(null_sink_mod_);
        return false;
    }
    return true;
}

bool PulseVirtualMicSink::write_frames(const int16_t* pcm_in, size_t frame_count) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!pa_ || !pcm_in || frame_count == 0) return false;
    int err = 0;
    size_t bytes = frame_count * channels_ * sizeof(int16_t);
    return pa_simple_write(pa_, pcm_in, bytes, &err) >= 0;
}

void PulseVirtualMicSink::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (pa_) {
        pa_simple_free(pa_);
        pa_ = nullptr;
    }
    pactl_unload_module(remap_src_mod_);
    pactl_unload_module(null_sink_mod_);
}

// ============================================================================
// PulseMicCapture
// ============================================================================
PulseMicCapture::~PulseMicCapture() {
    close();
}

bool PulseMicCapture::init(uint32_t sample_rate, uint8_t channels) {
    close();
    channels_ = channels ? channels : 1;

    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = sample_rate;
    ss.channels = channels_;

    uint32_t frag_bytes = (sample_rate / 100) * channels_ * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = frag_bytes * 4;
    attr.fragsize = frag_bytes;
    attr.tlength = static_cast<uint32_t>(-1);
    attr.prebuf = static_cast<uint32_t>(-1);
    attr.minreq = static_cast<uint32_t>(-1);

    int err = 0;
    pa_ = pa_simple_new(nullptr, "RaguDesk", PA_STREAM_RECORD, "@DEFAULT_SOURCE@",
                        "Local Mic Capture", &ss, nullptr, &attr, &err);
    return pa_ != nullptr;
}

bool PulseMicCapture::read_frames(int16_t* pcm_out, size_t frame_count) {
    if (!pa_ || !pcm_out || frame_count == 0) return false;
    int err = 0;
    size_t bytes = frame_count * channels_ * sizeof(int16_t);
    return pa_simple_read(pa_, pcm_out, bytes, &err) >= 0;
}

void PulseMicCapture::close() {
    if (pa_) {
        pa_simple_free(pa_);
        pa_ = nullptr;
    }
}

// ============================================================================
// PulseAudioPlayback
// ============================================================================
PulseAudioPlayback::~PulseAudioPlayback() {
    close();
}

bool PulseAudioPlayback::init(uint32_t sample_rate, uint8_t channels) {
    close();
    channels_ = channels;

    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = sample_rate;
    ss.channels = channels;

    uint32_t chunk_bytes = (sample_rate / 100) * channels * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = chunk_bytes * 6;
    attr.tlength = chunk_bytes * 2;
    attr.prebuf = chunk_bytes;
    attr.minreq = chunk_bytes;
    attr.fragsize = static_cast<uint32_t>(-1);

    int err = 0;
    pa_ = pa_simple_new(nullptr, "RaguDesk", PA_STREAM_PLAYBACK, nullptr,
                        "Remote Desktop Audio", &ss, nullptr, &attr, &err);
    return pa_ != nullptr;
}

bool PulseAudioPlayback::write_frames(const int16_t* pcm_in, size_t frame_count) {
    if (!pa_ || !pcm_in || frame_count == 0) return false;
    int err = 0;
    size_t bytes = frame_count * channels_ * sizeof(int16_t);
    return pa_simple_write(pa_, pcm_in, bytes, &err) >= 0;
}

void PulseAudioPlayback::close() {
    if (pa_) {
        pa_simple_free(pa_);
        pa_ = nullptr;
    }
}

} // namespace novadesk
