#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace ps2::iop::sio2 {

// The EE owner publishes one complete sample per tick. The serial driver
// and direct controller calls consume the same latch. SDL only reads rumble.
struct Sample {
    std::uint16_t buttons{};
    std::array<std::uint8_t, 4> axes{128, 128, 128, 128};  // right x/y, left x/y
    std::uint8_t l2 = 255, r2 = 255, cross = 255, square = 255;
    bool connected{};
    bool operator==(const Sample &) const = default;

    std::uint8_t pressure(unsigned index) const {
        constexpr std::array<unsigned, 12> order{5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};
        if (!(buttons & (1u << order[index]))) return 0;
        switch (index) {
        case 6: return cross;
        case 7: return square;
        case 10: return l2;
        case 11: return r2;
        default: return 255;
        }
    }
};

inline std::array<Sample, 2> ports{Sample{.connected = true}, Sample{}};
inline std::array<std::atomic<std::uint16_t>, 2> motors{};

inline void publish(unsigned port, const Sample &value) {
    ports[port] = value;
    if (!value.connected) motors[port].store(0, std::memory_order_relaxed);
}

inline const Sample &sample(unsigned port) { return ports[port]; }

inline void neutralize_ports() {
    for (unsigned port = 0; port < ports.size(); ++port) {
        ports[port] = Sample{.connected = ports[port].connected};
        motors[port].store(0, std::memory_order_relaxed);
    }
}

inline bool drive_motors(unsigned port, bool small, std::uint8_t large) {
    if (port >= ports.size() || !ports[port].connected) return false;
    motors[port].store(static_cast<std::uint16_t>(small | (large << 8)), std::memory_order_relaxed);
    return true;
}

inline std::uint16_t rumble(unsigned port) {
    return port < motors.size() ? motors[port].load(std::memory_order_relaxed) : 0;
}

} // namespace ps2::iop::sio2

namespace ps2 {
using PadSample = iop::sio2::Sample;
} // namespace ps2
