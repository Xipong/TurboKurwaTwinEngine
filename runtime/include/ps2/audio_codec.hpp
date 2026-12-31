#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace ps2::audio::adx {

struct History {
    std::int16_t newest{}, older{};
    bool operator==(const History &) const = default;
};
struct Coefficients { std::int16_t newest, older; };

// CRI v4 truncates both Q12 coefficients. The container reader validates
// 0 < cutoff < sample_rate / 2 before opening the stream.
inline Coefficients coefficients(std::uint32_t sample_rate, std::uint16_t cutoff) {
    const double b = std::sqrt(2.0) - 1.0;
    const double a = std::sqrt(2.0) - std::cos(2.0 * std::acos(-1.0) * cutoff / sample_rate);
    const double c = (a - std::sqrt((a + b) * (a - b))) / b;
    return {static_cast<std::int16_t>(c * 8192), static_cast<std::int16_t>(-c * c * 4096)};
}

// Some readers reserve bits 13 and 14; others consume the whole scale word.
// A valid block always has a nonzero scale. Zero signals an end marker.
enum class ScaleMask : std::uint16_t { low13 = 0x1fff, low15 = 0x7fff };
inline std::uint16_t block_scale(std::span<const std::uint8_t, 2> bytes, ScaleMask mask) {
    const unsigned word = (unsigned(bytes[0]) << 8) | bytes[1];
    return word & 0x8000 ? 0 : (word & static_cast<unsigned>(mask)) + 1;
}

// Both the whole-block decoder and callers resuming within a sample pair
// use wrapping 32-bit arithmetic before the arithmetic shift and saturation.
inline std::int32_t prediction(std::uint32_t newer_product, std::uint32_t older_product) {
    return std::bit_cast<std::int32_t>(newer_product + older_product) >> 12;
}
inline std::int32_t sample_sum(std::int32_t predicted, std::uint32_t delta, std::uint32_t scale) {
    return std::bit_cast<std::int32_t>(std::uint32_t(predicted) + delta * scale);
}
inline int signed_nibble(int nibble) { return (nibble ^ 8) - 8; }

namespace detail {
inline std::int16_t step(int nibble, std::uint16_t scale, Coefficients coef, History &history) {
    const auto predicted = prediction(coef.newest * history.newest, coef.older * history.older);
    const auto raw = sample_sum(predicted, std::uint32_t(signed_nibble(nibble)), scale);
    history.older = history.newest;
    history.newest = static_cast<std::int16_t>(std::clamp(raw, -32768, 32767));
    return history.newest;
}
} // namespace detail

inline bool decode_block(std::span<const std::uint8_t, 18> block, ScaleMask mask, Coefficients coef,
                         History &history, std::span<std::int16_t, 32> pcm) {
    const auto scale = block_scale(block.first<2>(), mask);
    if (!scale) return false;
    for (unsigned i = 0; i < 16; ++i) {
        const auto byte = block[i + 2];
        pcm[2 * i] = detail::step(byte >> 4, scale, coef, history);
        pcm[2 * i + 1] = detail::step(byte & 15, scale, coef, history);
    }
    return true;
}

// Two consecutive channel blocks produce interleaved PCM. Validate both
// headers before changing either channel. Preroll advances only histories.
template<bool publish>
inline bool decode_stereo_block(std::span<const std::uint8_t, 36> block, ScaleMask mask, Coefficients coef,
                                std::array<History, 2> &histories, std::span<std::int16_t, 64> pcm) {
    const auto left_scale = block_scale(block.first<2>(), mask);
    const auto right_scale = block_scale(block.subspan<18, 2>(), mask);
    if (!left_scale || !right_scale) return false;
    auto &[left, right] = histories;
#if defined(__SSE2__) || defined(_M_X64)
    if constexpr (!publish) {
        const auto weights = _mm_setr_epi16(coef.newest, coef.older, coef.newest, coef.older, 0, 0, 0, 0);
        auto history = _mm_setr_epi16(left.newest, left.older, right.newest, right.older, 0, 0, 0, 0);
        const auto advance = [&](int nl, int nr) {
            const auto predict = _mm_srai_epi32(_mm_madd_epi16(history, weights), 12);
            const auto input = _mm_setr_epi32(signed_nibble(nl) * left_scale, signed_nibble(nr) * right_scale, 0, 0);
            const auto result = _mm_packs_epi32(_mm_add_epi32(predict, input), _mm_setzero_si128());
            history = _mm_unpacklo_epi16(result, _mm_shufflelo_epi16(history, _MM_SHUFFLE(0, 0, 2, 0)));
        };
        for (unsigned i = 0; i < 16; ++i) {
            const auto l = block[i + 2], r = block[i + 20];
            advance(l >> 4, r >> 4);
            advance(l & 15, r & 15);
        }
        left = {static_cast<std::int16_t>(_mm_extract_epi16(history, 0)),
                static_cast<std::int16_t>(_mm_extract_epi16(history, 1))};
        right = {static_cast<std::int16_t>(_mm_extract_epi16(history, 2)),
                 static_cast<std::int16_t>(_mm_extract_epi16(history, 3))};
        return true;
    }
#endif
    const auto advance = [&](unsigned index, int nl, int nr) {
        const auto l = detail::step(nl, left_scale, coef, left);
        const auto r = detail::step(nr, right_scale, coef, right);
        if constexpr (publish) {
            pcm[index] = l;
            pcm[index + 1] = r;
        }
    };
    for (unsigned i = 0; i < 16; ++i) {
        const auto l = block[i + 2], r = block[i + 20];
        advance(4 * i, l >> 4, r >> 4);
        advance(4 * i + 2, l & 15, r & 15);
    }
    return true;
}

} // namespace ps2::audio::adx
