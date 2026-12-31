#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace ps2::audio {

inline constexpr std::uint32_t phase_one_q15 = 1u << 15;

// Add mono PCM to both channels of a wide bus. Phase zero carries silence;
// phase one carries pcm[0]. The caller bounds the destination so that the
// last phase is <= pcm.size() * phase_one_q15 and the bus has headroom.
inline void mix_mono_linear(std::span<std::int32_t[2]> bus, std::span<const std::int16_t> pcm,
                            std::uint32_t frame, std::uint32_t step_q15, std::int16_t gain_q8) {
    const auto emit = [gain_q8](std::int32_t (&out)[2], std::int32_t sample) {
        const auto output = (sample * gain_q8) >> 8;
        out[0] += output;
        out[1] += output;
    };
    if (bus.size() >= 3 && step_q15 == phase_one_q15 / 2) {
        // At half rate alternate carried samples and midpoints. Preserve
        // signed rounding and odd starting phases across split requests.
        auto index = frame / 2;
        std::int32_t previous = index ? pcm[index - 1] : 0;
        std::size_t i = 0;
        if (frame & 1u) {
            const std::int32_t next = pcm[index++];
            emit(bus[i++], (previous + next) >> 1);
            previous = next;
        }
        while (i + 1 < bus.size()) {
            const std::int32_t next = pcm[index++];
            emit(bus[i++], previous);
            emit(bus[i++], (previous + next) >> 1);
            previous = next;
        }
        if (i < bus.size()) emit(bus[i], previous);
        return;
    }
    auto phase = std::uint64_t(frame) * step_q15;
    for (auto &out : bus) {
        const auto index = phase >> 15;
        const auto fraction = static_cast<std::int32_t>(phase & (phase_one_q15 - 1));
        const std::int32_t previous = index ? pcm[index - 1] : 0;
        auto sample = previous;
        if (fraction) sample += ((pcm[index] - previous) * fraction) >> 15;
        emit(out, sample);
        phase += step_q15;
    }
}

} // namespace ps2::audio
