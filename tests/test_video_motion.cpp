// Exercise a moving, textured foreground, then discard the decoder's references.
// Every advertised recovery frame must decode in a completely fresh decoder.
#include "../platform/linux/ffmpeg_decoder.hpp"
#include "../platform/linux/ffmpeg_encoder.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

using namespace novadesk;

namespace {
constexpr unsigned width = 640, height = 360;
constexpr unsigned object_width = 80, top = 108, bottom = 252;

void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

unsigned object_x(unsigned index) {
    return 16 + (index * 20) % (width - object_width - 32);
}

void draw_scene(std::vector<uint8_t>& pixels, unsigned index) {
    const unsigned left = object_x(index);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const bool stripe = y >= top && y < bottom;
            const bool foreground = stripe && x >= left && x < left + object_width;
            const unsigned scroll = x + 11 * index;
            const uint8_t gray = foreground ? 235 : stripe ? 24 :
                32 + ((scroll / 3 ^ (y + index) / 5) * 37 + scroll / 12) % 172;
            const size_t pos = (y * width + x) * 4;
            std::fill_n(pixels.data() + pos, 3, gray);
        }
    }
}

void check_motion(bool intra_refresh, EncoderBackendPref backend = EncoderBackendPref::SOFTWARE,
                  VideoCodec codec = VideoCodec::H264) {
    const bool hardware = backend != EncoderBackendPref::SOFTWARE;
    VideoEncodeConfig config;
    config.width = width;
    config.height = height;
    config.fps = hardware ? 120 : 60;
    config.bitrate_kbps = hardware ? 7000 : 3500;
    config.codec = codec;
    config.prefer_hw = hardware;
    config.backend_pref = backend;
    // Cross a periodic refresh after the last forced IDR.
    const unsigned frames = intra_refresh ? 2 * config.fps + 80 : 96;
    config.intra_refresh = intra_refresh;
    FFmpegVideoEncoder encoder;
    const bool ready = encoder.init(config);
    if (hardware) {
        const std::string name = std::string(codec == VideoCodec::H264 ? "h264" : "hevc") +
                                 (backend == EncoderBackendPref::VAAPI ? "_vaapi" : "_vulkan");
        if (!ready || encoder.name() != name) {
            std::cout << "[SKIP] " << name << " unavailable\n";
            return;
        }
    }
    require(ready, "Cannot open a software H.264 encoder");
    FFmpegVideoDecoder decoder;
    std::vector<uint8_t> pixels(width * height * 4, 255);
    EncodedPacket packet;
    uint64_t squared_error = 0, bytes = 0;
    double worst_trail = 0;
    auto elapsed = std::chrono::steady_clock::duration::zero();
    for (unsigned i = 0; i < frames; ++i) {
        draw_scene(pixels, i);
        const bool restart = i == 0 || i == 28 || i == 65;
        if (restart) {
            encoder.force_keyframe();
            if (i == 28) {
                CapturedFrame missing{};
                require(!encoder.encode(missing, packet), "Invalid capture was accepted");
            }
        }
        CapturedFrame frame{};
        frame.width = width;
        frame.height = height;
        frame.stride = width * 4;
        frame.bgra_data = pixels.data();
        auto start = std::chrono::steady_clock::now();
        const bool encoded = encoder.encode(frame, packet);
        elapsed += std::chrono::steady_clock::now() - start;
        require(encoded && !packet.data.empty(), "Missing encoded picture");
        require(!restart || packet.is_keyframe, "Lost keyframe request");
        if (packet.is_keyframe)
            require(decoder.init(packet.codec, DecoderBackendPref::SOFTWARE), "Decoder failed");
        bytes += packet.data.size();
        DecodedFrame decoded;
        require(decoder.decode(packet.data.data(), packet.data.size(), decoded), "Undecodable restart or delta");
        require(decoded.width == width && decoded.height == height, "Incorrect dimensions");
        unsigned trail_error = 0, trail_samples = 0;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const int gray = pixels[(y * width + x) * 4];
                const int expected = 16 + (219 * gray + 127) / 255;
                const int error = decoded.y[y * decoded.y_stride + x] - expected;
                squared_error += error * error;
                if (i && y >= top && y < bottom && x >= object_x(i - 1) &&
                    x < object_x(i - 1) + object_width && gray == 24) {
                    trail_error += std::abs(error);
                    ++trail_samples;
                }
            }
        }
        if (trail_samples) worst_trail = std::max(worst_trail, double(trail_error) / trail_samples);
    }
    const double mse = double(squared_error) / (width * height * frames);
    const double psnr = 10 * std::log10(255.0 * 255.0 / mse);
    std::cout << encoder.name() << " fps=" << config.fps << " refresh=" << intra_refresh << " decoded=" << frames
              << " PSNR-Y=" << psnr << " dB, peak trail MAE=" << worst_trail
              << " bitrate=" << bytes * 8.0 * config.fps / frames / 1e6 << " Mbps"
              << " encode=" << std::chrono::duration<double, std::milli>(elapsed).count() / frames
              << " ms\n" << std::flush;
    require(worst_trail < 12.0, "Stale foreground visible on the cleared background");
}
} // namespace

int main(int argc, char** argv) {
    try {
        check_motion(false);
        check_motion(true);
        if (argc == 2 && std::string_view(argv[1]) == "--gpu") {
            for (auto backend : {EncoderBackendPref::VAAPI, EncoderBackendPref::VULKAN})
                for (auto codec : {VideoCodec::H264, VideoCodec::HEVC})
                    check_motion(true, backend, codec);
        }
        std::cout << "[PASS] Moving edge and independent recovery frames\n";
    } catch (const std::exception& e) {
        std::cerr << "[FAIL] " << e.what() << '\n';
        return 1;
    }
}
