#pragma once

#include "ps2/state_stream.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>

namespace ps2::audio::sequence {

// A service quantum starts with one grant. Advance only through the next
// event, retaining unspent credit for other events at the same deadline.
// The owner supplies a positive tick cost and quantum in matching units.
template<std::uint64_t Credit>
struct QuantumClock {
    static_assert(Credit > 0);
    std::uint64_t quantum{};
    std::uint64_t unused_credit{};

    std::uint64_t next(std::uint64_t cost) const {
        const auto missing = cost > unused_credit ? cost - unused_credit : 0;
        const auto elapsed = missing / Credit + (missing % Credit != 0);
        return elapsed > std::numeric_limits<std::uint64_t>::max() - quantum
            ? std::numeric_limits<std::uint64_t>::max()
            : quantum + elapsed;
    }

    std::uint32_t advance(std::uint64_t tick_cost, std::uint32_t ticks, std::uint64_t available) {
        if (available < quantum) return 0;
        const auto through = std::min(next(tick_cost * ticks), available);
        unused_credit += (through - quantum) * Credit;
        quantum = through;
        const auto earned = std::min<std::uint64_t>(unused_credit / tick_cost, ticks);
        unused_credit -= earned * tick_cost;
        return static_cast<std::uint32_t>(earned);
    }

    void start(std::uint64_t minimum_quantum) {
        quantum = minimum_quantum;
        unused_credit = Credit;
    }

    void state(ps2::state::Stream &stream) {
        stream.fields(quantum, unused_credit);
    }
};

// libsd pitch calculation: use separate truncated Q15 tables before octave
// rounding, then convert the source rate to the SPU's 48 kHz reference.
// Each entry is floor(32768 * 2^(index/12)) or floor(32768 * 2^(index/1536)).
inline constexpr std::array<std::uint16_t, 12> semitone_pitch{{
    32768, 34716, 36780, 38967, 41285, 43740, 46340, 49096,
    52015, 55108, 58385, 61857,
}};
inline constexpr std::array<std::uint16_t, 128> fraction_pitch{{
    32768, 32782, 32797, 32812, 32827, 32842, 32856, 32871,
    32886, 32901, 32916, 32931, 32945, 32960, 32975, 32990,
    33005, 33020, 33035, 33050, 33065, 33080, 33094, 33109,
    33124, 33139, 33154, 33169, 33184, 33199, 33214, 33229,
    33244, 33259, 33274, 33289, 33304, 33319, 33334, 33349,
    33364, 33379, 33394, 33410, 33425, 33440, 33455, 33470,
    33485, 33500, 33515, 33530, 33546, 33561, 33576, 33591,
    33606, 33621, 33636, 33652, 33667, 33682, 33697, 33712,
    33728, 33743, 33758, 33773, 33789, 33804, 33819, 33834,
    33850, 33865, 33880, 33896, 33911, 33926, 33941, 33957,
    33972, 33987, 34003, 34018, 34033, 34049, 34064, 34080,
    34095, 34110, 34126, 34141, 34157, 34172, 34187, 34203,
    34218, 34234, 34249, 34265, 34280, 34296, 34311, 34327,
    34342, 34358, 34373, 34389, 34404, 34420, 34435, 34451,
    34466, 34482, 34497, 34513, 34528, 34544, 34560, 34575,
    34591, 34606, 34622, 34638, 34653, 34669, 34685, 34700,
}};

inline std::uint16_t wave_pitch(unsigned sample_rate, int semitones, int fractional) {
    semitones += fractional / 128;
    fractional %= 128;
    if (fractional < 0) {
        --semitones;
        fractional += 128;
    }
    int octave = semitones / 12;
    int note = semitones % 12;
    if (note < 0) {
        --octave;
        note += 12;
    }
    auto pitch = (unsigned(semitone_pitch[note]) * fraction_pitch[fractional]) >> 16;
    const int shift = 2 - octave;
    if (shift >= 32) return 0;
    if (shift > 0) pitch = (pitch + (1u << (shift - 1))) >> shift;
    const auto rate = (std::uint64_t(sample_rate) * 0x057619f1u) >> 26;
    return static_cast<std::uint16_t>(std::min<std::uint64_t>((pitch * rate) >> 16, 0x3fffu));
}

inline std::uint16_t bent_pitch(unsigned rate, int semitones, int detune, std::uint16_t bend,
                                std::uint16_t down, std::uint16_t up) {
    const int offset = int(bend) - 8192;
    const int range = offset < 0 ? down : up;
    return wave_pitch(rate, semitones, detune + range * offset / 8192);
}

// Signed pan mirrors at either endpoint and flips the phase on reflection.
struct Pan {
    std::int16_t offset{};
    bool negative_phase{};
};

inline unsigned ratio_q7(unsigned value) { return value * 128 / 127; }

inline Pan position_voice(int authored_pan, int adjustment, bool phase_pan) {
    adjustment = std::clamp(adjustment, -63, 63);
    if (!phase_pan)
        return {static_cast<std::int16_t>(std::min(std::abs(authored_pan), 127) + adjustment - 64), false};

    auto angle = std::abs(authored_pan) + adjustment;
    auto invert = authored_pan < 0;
    if (angle < 0) {
        angle = -angle;
        invert = !invert;
    }
    if (angle >= 128) {
        angle = 256 - angle;
        invert = !invert;
    }
    return {static_cast<std::int16_t>(angle - 64), invert};
}

inline std::array<std::int16_t, 2> output_gain(unsigned channel_gain, unsigned group_gain,
                                               unsigned left, unsigned right, bool negative_phase) {
    const auto group_level = (channel_gain * group_gain) >> 8;
    const int phase = negative_phase ? -2 : 2;
    return {
        static_cast<std::int16_t>(phase * int(std::min(0x3fffu, (group_level * left) >> 7))),
        static_cast<std::int16_t>(phase * int(std::min(0x3fffu, (group_level * right) >> 7)))
    };
}

inline std::array<std::int16_t, 2> output_gain(unsigned channel_gain, unsigned group_gain, Pan pan) {
    const auto attenuated = std::max(0, (63 - std::abs(int(pan.offset))) * 128 / 63);
    const auto left = pan.offset > 0 ? unsigned(attenuated) : 128u;
    const auto right = pan.offset < 0 ? unsigned(attenuated) : 128u;
    return output_gain(channel_gain, group_gain, left, right, pan.negative_phase);
}

inline std::array<std::int16_t, 2> modulated_gain(unsigned channel_gain, unsigned group_gain,
                                                  std::int32_t pan_q12) {
    const int angle = static_cast<std::int8_t>(pan_q12 / 4096);
    const unsigned left = angle >= 127 ? 0u : angle > 64 ? unsigned((128 - angle) * 2) : 128u;
    const unsigned right = angle < 64 ? unsigned(angle * 2) & 255u : 128u;
    return output_gain(channel_gain, group_gain, left, right, false);
}

inline unsigned channel_level(unsigned raw_gain, unsigned channel_q7, unsigned expression_q7) {
    return (channel_q7 * expression_q7 * raw_gain) >> 14;
}

template<unsigned FractionBits>
struct NoteRamp {
    static_assert(FractionBits < 31);
    std::uint64_t first_quantum{};
    std::int32_t from{}, target{}, velocity{};
    std::uint32_t duration{};

    void start(std::uint64_t quantum, int current_q, int end, int delta_q, unsigned ticks) {
        ticks = std::max(1u, ticks);
        first_quantum = quantum;
        from = current_q;
        target = end;
        velocity = static_cast<std::int32_t>(std::int64_t(delta_q) / ticks);
        duration = ticks;
    }

    bool active(std::uint64_t through) const { return duration && through >= first_quantum; }

    std::int64_t value(std::uint64_t through) {
        const auto elapsed = through - first_quantum;
        constexpr auto scale = 1 << FractionBits;
        if (elapsed < duration) return from + std::int64_t(elapsed) * velocity;
        duration = 0;
        return std::int64_t(target) * scale;
    }

    void state(ps2::state::Stream &stream) {
        stream.fields(first_quantum, from, target, velocity, duration);
    }
};

enum class Direction { increasing, decreasing };

// Absolute level and circular pan have independent start times. Retargeting
// truncates the level to whole units but retains fractional pan position.
struct Modulation {
    std::int32_t gain_q16{}, pan_q12{};
    NoteRamp<16> gain;
    NoteRamp<12> pan;

    void reset(unsigned level, Pan position) {
        *this = {};
        gain_q16 = static_cast<std::int32_t>(level << 16);
        pan_q12 = (position.offset + 64) * 4096;
    }

    unsigned level() const { return unsigned(gain_q16 >> 16); }

    void ramp_gain(std::uint64_t start, int target, unsigned ticks) {
        const auto current = (gain_q16 >> 16) * 65536;
        gain.start(start, current, target, target * 65536 - current, ticks);
    }

    void ramp_pan(std::uint64_t start, int target, unsigned ticks, Direction direction) {
        auto delta = target - pan_q12 / 4096;
        if (direction == Direction::increasing && delta <= 0) delta += 256;
        if (direction == Direction::decreasing && delta >= 0) delta -= 256;
        pan.start(start, pan_q12, target, delta * 4096, ticks);
    }

    bool active(std::uint64_t through) const { return gain.active(through) || pan.active(through); }

    // True when the absolute pan controller has produced a new position.
    bool advance(std::uint64_t through) {
        if (gain.active(through)) gain_q16 = std::int32_t(gain.value(through));
        if (!pan.active(through)) return false;
        auto position = std::int32_t(pan.value(through));
        // The arc spans 256 positions but the signed endpoints are 255 apart.
        if (position > 127 * 4096) position -= 255 * 4096;
        if (position < -128 * 4096 + 1) position += 255 * 4096;
        pan_q12 = position;
        return true;
    }

    void state(ps2::state::Stream &stream) {
        stream.fields(gain_q16, pan_q12);
        gain.state(stream);
        pan.state(stream);
    }
};

} // namespace ps2::audio::sequence
