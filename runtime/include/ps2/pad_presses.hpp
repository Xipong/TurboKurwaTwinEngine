#pragma once
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace ps2 {
// Single owner (or the pad mailbox lock). A held level cannot encode two
// rising edges. Retain each extra press until a low sample separates them.
template<std::size_t Capacity, class Mask = std::uint16_t>
class PadPressQueue {
    struct Press { Mask bit; unsigned source, port; };
    std::array<Press, Capacity> pending_{};
    std::size_t size_{};
    std::array<Mask, 2> last_{};
public:
    bool push(unsigned port, unsigned source, Mask bit) {
        if (port >= 2 || !std::has_single_bit(bit) || size_ == Capacity) return false;
        pending_[size_++] = {bit, source, port};
        return true;
    }
    void revoke(unsigned port, unsigned source) {
        std::size_t keep = 0;
        for (std::size_t i = 0; i < size_; ++i)
            if (pending_[i].port != port || pending_[i].source != source) pending_[keep++] = pending_[i];
        size_ = keep;
    }
    void clear() { size_ = 0; last_ = {}; }
    std::array<Mask, 2> latch(const std::array<Mask, 2> &held) {
        std::array<Mask, 2> emitted{}, waiting{};
        std::size_t keep = 0;
        for (std::size_t i = 0; i < size_; ++i) {
            const auto press = pending_[i];
            const auto p = press.port;
            if ((last_[p] | emitted[p]) & press.bit) {
                waiting[p] |= press.bit;
                pending_[keep++] = press;
            } else emitted[p] |= press.bit;
        }
        size_ = keep;
        for (unsigned p = 0; p < 2; ++p)
            last_[p] = emitted[p] | (held[p] & ~(waiting[p] & last_[p]));
        return last_;
    }
};

// A window poll transfers these edges exactly once, together with the live
// sample. Other sources (keyboard and triggers) must never be forced low.
struct ControllerPresses {
    std::array<std::uint8_t, 16> rises{};
    std::uint16_t held{}, other{};
    bool ready{};
};

class ControllerLatch {
    PadPressQueue<512> queue_;
    std::array<std::uint16_t, 2> held_{}, exclusive_{}, previous_{};
public:
    void publish(unsigned port, const ControllerPresses &batch) {
        if (!batch.ready) {
            queue_.revoke(port, 0);
            held_[port] = exclusive_[port] = 0;
            return;
        }
        held_[port] = batch.held;
        exclusive_[port] = batch.held & ~batch.other;
        for (unsigned i = 0; i < batch.rises.size(); ++i)
            for (unsigned n = 0; n < batch.rises[i]; ++n)
                if (!queue_.push(port, 0, std::uint16_t(1u << i))) return;
    }
    // Operate on a copy, never feed projected taps back into producer state.
    void adjust(auto (&pads)[2], unsigned &apply) {
        const auto pressed = queue_.latch(held_);
        for (unsigned p = 0; p < 2; ++p) {
            auto &pad = pads[p];
            pad.buttons = (pad.buttons & ~exclusive_[p]) | pressed[p];
            // Digital face/shoulder presses win over simultaneous partial pedals.
            if (pressed[p] & (1u << 14)) pad.cross = 255;
            if (pressed[p] & (1u << 15)) pad.square = 255;
            if (pressed[p] & (1u << 8)) pad.l2 = 255;
            if (pressed[p] & (1u << 9)) pad.r2 = 255;
            if (pressed[p] != previous_[p]) apply |= 1u << p;
        }
        previous_ = pressed;
    }
};
} // namespace ps2
