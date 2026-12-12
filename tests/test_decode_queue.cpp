#include "core/decode_queue.hpp"

#include <chrono>
#include <cstdio>

using namespace novadesk;
using namespace std::chrono_literals;

static ReassembledFrame frame(uint32_t id, bool key = false) {
    ReassembledFrame f;
    f.frame_id = id;
    f.video_flags = key ? kVideoFlagKeyframe : 0;
    f.data = {static_cast<uint8_t>(id)};
    return f;
}

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "DecodeQueue line %d: %s\n", __LINE__, #expr); return 1; \
} } while (false)

int main() {
    DecodeQueue q;
    const auto start = DecodeQueue::Clock::time_point{};

    // Reordering/FEC can cause a burst of many valid frames in one recv loop.
    for (unsigned i = 0; i < DecodeQueue::kCapacity; ++i) CHECK(q.push(frame(i, i == 0)));
    for (unsigned i = 0; i < DecodeQueue::kCapacity; ++i) {
        CHECK(!q.empty());
        const auto f = q.pop();
        CHECK(f.frame_id == i && f.data.at(0) == static_cast<uint8_t>(i));
    }
    CHECK(q.empty() && !q.poll_pli(start));

    for (unsigned i = 0; i < DecodeQueue::kCapacity; ++i) CHECK(q.push(frame(i)));
    CHECK(!q.push(frame(100)));
    CHECK(q.empty() && q.poll_pli(start));
    CHECK(!q.push(frame(101)));
    CHECK(!q.poll_pli(start + 249ms));
    CHECK(q.poll_pli(start + 250ms));
    CHECK(q.push(frame(102, true)));
    CHECK(q.push(frame(103)));
    CHECK(!q.poll_pli(start + 1s));
    CHECK(q.pop().frame_id == 102);
    q.on_decode_error();
    CHECK(q.empty() && !q.push(frame(104)));
    CHECK(q.poll_pli(start + 1s));

    // A keyframe arriving concurrently with a failed decode stays usable.
    CHECK(q.push(frame(105, true)));
    CHECK(q.push(frame(106)));
    CHECK(q.push(frame(107, true)));
    CHECK(q.push(frame(108)));
    q.on_decode_error();
    CHECK(q.pop().frame_id == 107);
    CHECK(q.pop().frame_id == 108);
    CHECK(q.empty() && !q.poll_pli(start + 2s));

    std::puts("Decode queue: ordered bursts, overflow, PLI retry and keyframe recovery passed.");
}
