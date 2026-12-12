#include "../platform/linux/wayland_capture.hpp"

extern "C" {
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/raw.h>
}

#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "PipeWire frame test, line %d: %s\n", __LINE__, #expr); \
    std::abort(); } } while (false)

// Only this executable substitutes the PipeWire queue. All SPA metadata,
// mmap, descriptor duplication, publication and recycling use the real code.
struct pw_thread_loop { bool locked = false; };
struct pw_stream {
    pw_thread_loop loop;
    bool active = true;
    std::deque<pw_buffer*> incoming;
};

extern "C" {
void pw_thread_loop_lock(pw_thread_loop* loop) { CHECK(!loop->locked); loop->locked = true; }
void pw_thread_loop_unlock(pw_thread_loop* loop) { CHECK(loop->locked); loop->locked = false; }
int pw_stream_set_active(pw_stream* stream, bool active) {
    CHECK(stream->loop.locked);
    stream->active = active;
    return 0;
}
pw_buffer* pw_stream_dequeue_buffer(pw_stream* stream) {
    CHECK(stream->loop.locked);
    if (stream->incoming.empty()) return nullptr;
    auto* buffer = stream->incoming.front();
    stream->incoming.pop_front();
    return buffer;
}
int pw_stream_queue_buffer(pw_stream* stream, pw_buffer* buffer) {
    CHECK(stream->loop.locked);
    ++*static_cast<int*>(buffer->user_data);
    return 0;
}
}

namespace novadesk {

struct TestBuffer {
    int returns = 0;
    std::array<uint8_t, 88> bytes{}; // Four 16-byte rows + 4 bytes padding each, 8-byte offset.
    spa_chunk chunk{};
    spa_data data{};
    spa_meta_header header{};
    spa_meta meta{SPA_META_Header, sizeof(header), &header};
    spa_buffer spa{1, 1, &meta, &data};
    pw_buffer buffer{};

    TestBuffer(uint8_t value, uint32_t type) {
        bytes.fill(value);
        chunk.offset = 8;
        chunk.stride = 20;
        chunk.size = 80;
        data.type = type;
        data.chunk = &chunk;
        data.maxsize = bytes.size();
        data.fd = -1;
        if (type == SPA_DATA_MemPtr) {
            data.data = bytes.data();
        } else {
            data.fd = memfd_create("frame", MFD_CLOEXEC);
            CHECK(data.fd >= 0);
            CHECK(pwrite(data.fd, bytes.data(), bytes.size(), 0) == static_cast<ssize_t>(bytes.size()));
        }
        buffer.buffer = &spa;
        buffer.user_data = &returns;
    }
    ~TestBuffer() { if (data.fd >= 0) close(data.fd); }
};

struct WaylandFrameTest {
    pw_stream stream;
    WaylandScreenCapture capture;

    WaylandFrameTest() {
        capture.pw_stream_ = &stream;
        capture.pw_loop_ = &stream.loop;
        capture.neg_format_ = SPA_VIDEO_FORMAT_BGRA;
        capture.neg_w_ = capture.neg_h_ = 4;
    }

    ~WaylandFrameTest() {
        CHECK(!stream.loop.locked && stream.incoming.empty());
        capture.pw_stream_ = nullptr;
        capture.pw_loop_ = nullptr;
    }

    void feed(std::initializer_list<TestBuffer*> frames) {
        for (auto* frame : frames) stream.incoming.push_back(&frame->buffer);
        pw_thread_loop_lock(&stream.loop);
        capture.on_pw_process();
        pw_thread_loop_unlock(&stream.loop);
    }

    CapturedFrame get() {
        CapturedFrame frame;
        CHECK(capture.capture_frame(frame));
        CHECK(frame.width == 4 && frame.height == 4 && frame.stride == 16);
        return frame;
    }

    void run() {
        TestBuffer first(10, SPA_DATA_DmaBuf), skipped(20, SPA_DATA_DmaBuf), last(30, SPA_DATA_DmaBuf);
        // No pre-warming. The first image must reach the GPU before any CPU readback.
        feed({&first});
        CHECK(capture.pending_.pixels.empty());
        const auto held = get();
        CHECK(!held.bgra_data && held.dmabuf_offset == 8 && held.dmabuf_stride == 20);
        CHECK(held.dmabuf_fd != first.data.fd && fcntl(held.dmabuf_fd, F_GETFD) == FD_CLOEXEC);
        CHECK(get().dmabuf_fd == held.dmabuf_fd && first.returns == 0);
        capture.set_zero_copy_consumer(false);
        const auto fallback = get();
        CHECK(fallback.bgra_data && fallback.bgra_data[0] == 10 && fallback.bgra_data[63] == 10);
        CHECK(fallback.capture_ts_us == held.capture_ts_us && first.returns == 0);
        CHECK(get().bgra_data == fallback.bgra_data);
        capture.set_zero_copy_consumer(true);
        std::puts("[PASS] First DMA image skips CPU readback, retry works without new damage");
        feed({&skipped});
        const int pending_fd = capture.pending_.image.dmabuf_fd;
        feed({&last});
        CHECK(first.returns == 0 && skipped.returns == 1 && last.returns == 0);
        CHECK(fcntl(pending_fd, F_GETFD) < 0 && fcntl(held.dmabuf_fd, F_GETFD) >= 0);
        const auto swapped = get();
        CHECK(first.returns == 1 && fcntl(held.dmabuf_fd, F_GETFD) < 0 && last.returns == 0);
        CHECK(!swapped.bgra_data && swapped.dmabuf_fd >= 0);
        std::puts("[PASS] DMA lease survives idle and pending replacement, recycled exactly once on swap");

        TestBuffer good(40, SPA_DATA_MemPtr), bad(50, SPA_DATA_MemPtr), corrupt(60, SPA_DATA_MemPtr);
        bad.chunk.flags = SPA_CHUNK_FLAG_CORRUPTED;
        corrupt.header.flags = SPA_META_HEADER_FLAG_CORRUPTED;
        feed({&good, &bad, &corrupt});
        CHECK(good.returns == 1 && bad.returns == 1 && corrupt.returns == 1);
        good.bytes.fill(0); // Producer immediately reuses the returned buffer.
        const auto copied = get();
        CHECK(copied.bgra_data && copied.bgra_data[0] == 40 && copied.dmabuf_fd < 0);
        CHECK(last.returns == 1 && fcntl(swapped.dmabuf_fd, F_GETFD) < 0);
        std::puts("[PASS] Latest intact CPU image survives corrupt tail and producer reuse");

        TestBuffer segment(70, SPA_DATA_MemFd);
        segment.data.mapoffset = sysconf(_SC_PAGESIZE);
        segment.bytes[8] = 80;
        segment.bytes[28] = 90;
        CHECK(pwrite(segment.data.fd, segment.bytes.data(), segment.bytes.size(), segment.data.mapoffset)
              == static_cast<ssize_t>(segment.bytes.size()));
        feed({&segment});
        const auto mapped = get();
        CHECK(segment.returns == 1 && mapped.bgra_data);
        CHECK(mapped.bgra_data[0] == 80 && mapped.bgra_data[16] == 90);
        std::puts("[PASS] MemFd page offset, chunk offset and padded row stride");

        capture.set_zero_copy_consumer(false);
        capture.end_session();
        CHECK(!stream.active);
        CHECK(capture.ensure_pipewire_started() && stream.active);
        feed({&first});
        const auto resumed = get();
        CHECK(resumed.dmabuf_fd >= 0 && !resumed.bgra_data);
        std::puts("[PASS] A new session starts directly on DMA after a CPU fallback");

        TestBuffer cropped(90, SPA_DATA_DmaBuf);
        spa_meta_region crop{};
        crop.region.position = {1, 1};
        crop.region.size = {2, 2};
        cropped.meta = {SPA_META_VideoCrop, sizeof(crop), &crop};
        cropped.bytes[8 + 20 + 4] = 111;
        cropped.bytes[8 + 40 + 8] = 123;
        CHECK(pwrite(cropped.data.fd, cropped.bytes.data(), cropped.bytes.size(), 0)
              == static_cast<ssize_t>(cropped.bytes.size()));
        feed({&cropped});
        CHECK(capture.pending_.pixels.empty());
        CapturedFrame region{};
        CHECK(capture.capture_frame(region));
        CHECK(region.width == 2 && region.height == 2 && region.stride == 8);
        CHECK(region.dmabuf_fd < 0 && region.bgra_data);
        CHECK(region.bgra_data[0] == 111 && region.bgra_data[12] == 123);
        capture.end_session();
        CHECK(cropped.returns == 1);
        std::puts("[PASS] Cropped DMA reads only the selected region on the consumer thread");
    }
};

} // namespace novadesk

int main() {
    novadesk::WaylandFrameTest{}.run();
}
