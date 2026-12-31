#pragma once

#include <algorithm>
#include <cstdint>

namespace ps2::audio::native_pcm {

// Round a left-aligned signed sample to nearest even and cap positive overflow.
inline std::int16_t round_to_s16(std::int32_t fullscale) {
    const auto high = fullscale >> 16;
    const auto low = static_cast<std::uint16_t>(fullscale);
    const int increment = (low + 0x7fff + (high & 1)) >> 16;
    return static_cast<std::int16_t>(std::min(high + increment, 32767));
}

} // namespace ps2::audio::native_pcm
