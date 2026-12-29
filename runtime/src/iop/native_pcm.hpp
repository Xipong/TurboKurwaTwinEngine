#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace ps2::audio::native_pcm {

// Round a left-aligned signed sample to nearest even and cap positive overflow.
inline std::int16_t round_to_s16(std::int32_t fullscale) {
    const auto high = fullscale >> 16;
    const auto low = static_cast<std::uint16_t>(fullscale);
    const int increment = (low + 0x7fff + (high & 1)) >> 16;
    return static_cast<std::int16_t>(std::min(high + increment, 32767));
}

// Decoder-independent stereo summing boundary used by the production mixer.
// Gains are signed Q15 (-32768..32768); negative gain preserves phase inversion.
// Never clamp a source before summing: loud sources can cancel each other.
// A wide accumulator retains headroom for every voice/core; conversion to the
// current PCM16 device contract happens once, after all contributions are added.
class StereoMixer {
public:
    struct Sample {
        std::int64_t left{}, right{};
        std::array<std::int16_t, 2> pcm16() const {
            return {saturate(left), saturate(right)};
        }
    private:
        static std::int16_t saturate(std::int64_t value) {
            return static_cast<std::int16_t>(std::clamp<std::int64_t>(value, -32768, 32767));
        }
    };
    // This mixer is stack-local to one output frame and has no cursor, clock,
    // allocation, decoder or global source ownership.
    Sample add(std::int32_t left, std::int32_t right,
               std::int32_t gain_left = 32768, std::int32_t gain_right = 32768) {
        const Sample source{(std::int64_t(left) * gain_left) >> 15,
                            (std::int64_t(right) * gain_right) >> 15};
        total_.left += source.left;
        total_.right += source.right;
        return source; // caller may retain its separate pre-master diagnostic ring
    }
    std::array<std::int16_t, 2> pcm16() const { return total_.pcm16(); }
private:
    Sample total_{};
};

}
