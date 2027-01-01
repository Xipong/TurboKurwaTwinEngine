#pragma once

#include <algorithm>
#include <cmath>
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

// CRI uses a truncated Q8 amplitude, saturated before center-pan rounding.
inline std::int32_t cri_gain(std::int16_t attenuation_tenths_db) {
    const auto db = std::clamp<std::int32_t>(attenuation_tenths_db, -999, 0);
    const auto volume = static_cast<std::int32_t>(256.0 * std::pow(10.0, db / 200.0));
    return std::min(volume, 255);
}

inline std::int32_t cri_center_gain(std::int16_t attenuation_tenths_db) {
    return (cri_gain(attenuation_tenths_db) * 180 + 127) / 255;
}

// Only the output frame belongs in the checkpoint. Rebind the immutable
// mono clip on restore, deriving its Q15 step and terminal phase again.
class MonoCursor {
public:
    std::uint32_t frame{};

    bool configure(std::size_t samples, std::uint32_t rate, std::uint32_t mixer_rate) {
        limit_ = 0;
        if (!mixer_rate || !samples || samples > UINT32_MAX) return false;
        const auto step = std::uint64_t(rate) * phase_one_q15 / mixer_rate;
        if (!step || step > UINT32_MAX) return false;
        const auto extent = std::uint64_t(samples) * phase_one_q15;
        // Only exact 2x interpolation emits the final carried sample.
        const auto frames = (extent + step - 1) / step + (std::uint64_t(rate) * 2 == mixer_rate);
        if (frames > UINT32_MAX || frame >= frames) return false;
        step_ = static_cast<std::uint32_t>(step);
        limit_ = static_cast<std::uint32_t>(frames);
        samples_ = static_cast<std::uint32_t>(samples);
        return true;
    }

    bool finished() const { return frame >= limit_; }

    std::size_t mix(std::span<std::int32_t[2]> bus, std::span<const std::int16_t> pcm,
                    std::int16_t gain_q8) {
        if (finished() || pcm.size() != samples_) return 0;
        const auto count = std::min<std::size_t>(bus.size(), limit_ - frame);
        mix_mono_linear(bus.first(count), pcm, frame, step_, gain_q8);
        frame += static_cast<std::uint32_t>(count);
        return count;
    }

private:
    std::uint32_t step_{}, limit_{}, samples_{};
};

// CRI's hard-panned full-gain lane bypasses multiplication at gain 255.
// The other gains use the same signed Q8 rounding as the original mixer.
// Caller supplies exactly two interleaved samples per destination frame.
inline void mix_stereo_cri(std::span<std::int32_t[2]> bus,
                           std::span<const std::int16_t> pcm, std::int32_t gain) {
    for (std::size_t i = 0; i < bus.size(); ++i) {
        bus[i][0] += gain == 255 ? pcm[2*i] : (pcm[2*i] * gain) >> 8;
        bus[i][1] += gain == 255 ? pcm[2*i+1] : (pcm[2*i+1] * gain) >> 8;
    }
}

} // namespace ps2::audio
