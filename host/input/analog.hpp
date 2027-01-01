#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace host_input {

inline constexpr int trigger_threshold = 2000;
constexpr std::uint8_t raw_axis(int value) { return static_cast<std::uint8_t>((value + 32768) >> 8); }
constexpr std::uint8_t linear_pressure(int value) { return static_cast<std::uint8_t>(value * 255 / 32767); }

// A signed 16-bit stick has asymmetric halves. Keep the centre at 128 and
// rescale each side separately so both endpoints survive the dead zone.
constexpr std::uint8_t rescaled_axis(std::int16_t raw, int percent) {
    const int extent = raw < 0 ? 32768 : 32767;
    const int magnitude = raw < 0 ? -raw : raw;
    const int dead = extent * std::clamp(percent, 0, 100) / 100;
    if (magnitude <= dead) return 128;
    const int value = ((magnitude - dead) * (raw < 0 ? 128 : 127) + (extent - dead) / 2) / (extent - dead);
    return static_cast<std::uint8_t>(128 + (raw < 0 ? -value : value));
}

// Integrate relative mouse counts between samples. The window can poll many
// times per guest tick; only the millisecond clock advances the velocity filter.
class MouseStick {
public:
    void move(int dx, int dy) { dx_ += dx; dy_ += dy; }
    void reset() {
        // Clear motion on capture changes without restarting the sample interval.
        dx_ = dy_ = 0;
        vx_ = vy_ = 0;
    }
    std::array<std::uint8_t, 2> sample(std::uint32_t now, double speed, int invert, double deadzone) {
        const std::uint32_t dt = now - last_;
        if (dt >= 16) {
            vx_ = vx_ * 0.5 + 0.5 * dx_ / dt;
            vy_ = vy_ * 0.5 + 0.5 * dy_ / dt;
            dx_ = dy_ = 0;
            last_ = now;
        }
        const auto level = [&](double velocity) {
            double d = velocity * 60.0 * speed;
            if (std::abs(d) > 2.0) d += std::copysign(deadzone * 127.0, d);
            return static_cast<std::uint8_t>(std::clamp(128.0 + d, 0.0, 255.0));
        };
        return {level(invert & 1 ? -vx_ : vx_), level(invert & 2 ? -vy_ : vy_)};
    }
private:
    std::uint32_t last_{};
    std::int64_t dx_{}, dy_{};
    double vx_{}, vy_{};
};

} // namespace host_input
