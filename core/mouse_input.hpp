#pragma once

#include "protocol.hpp"

#include <cstdint>
#include <utility>

namespace novadesk {

inline std::vector<uint8_t> mouse_motion_packet(uint32_t sequence, float x, float y, bool relative) {
    ByteWriter w(14);
    w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MOUSE_MOVE));
    w.write_u32(sequence);
    w.write_u8(relative ? kMouseFlagRelative : 0);
    w.write_f32(x);
    w.write_f32(y);
    return std::move(w.data());
}

// UDP can reorder motion packets. Absolute positions supersede all previous
// input. Relative deltas can still be added once, even when they arrive late.
class MouseMotionOrder {
public:
    bool accept(uint32_t sequence, bool relative) {
        const uint32_t advance = sequence - newest_;
        if (!seen_ || static_cast<int32_t>(advance) > 0) {
            newest_ = sequence;
            if (!relative) seen_ = UINT64_MAX;
            else if (advance >= 64) seen_ = 1;
            else seen_ = (seen_ << advance) | 1;
            return true;
        }
        const uint32_t age = newest_ - sequence;
        if (!relative || age >= 64) return false;
        const uint64_t bit = uint64_t{1} << age;
        if (seen_ & bit) return false;
        seen_ |= bit;
        return true;
    }

private:
    uint32_t newest_ = 0;
    uint64_t seen_ = 0;
};

// One instance per client window, used only by its UI thread. Track only
// buttons forwarded to the host, so clicks on local controls stay local.
class MouseButtons {
public:
    bool empty() const { return held_ == 0; }

    template<class Send>
    void update(uint8_t button, bool down, float x, float y, Send&& send) {
        if (button == 0 || button > kButtonCount) return;
        const auto bit = static_cast<uint8_t>(1u << (button - 1));
        if (((held_ & bit) != 0) == down) return;
        held_ ^= bit;

        ByteWriter w(10);
        w.write_u8(button);
        w.write_u8(down ? 1 : 0);
        w.write_f32(x);
        w.write_f32(y);
        send(TcpMsgType::INPUT_MOUSE_BUTTON, std::move(w.data()));
    }

    template<class Send>
    void release_all(Send&& send) {
        // Negative coordinates release in place without moving the cursor.
        for (uint8_t button = 1; button <= kButtonCount; ++button) {
            update(button, false, -1.0f, -1.0f, send);
        }
    }

private:
    static constexpr uint8_t kButtonCount = 5;
    uint8_t held_ = 0;
};

} // namespace novadesk
