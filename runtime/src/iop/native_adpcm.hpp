#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace ps2::audio::native_adpcm {

inline constexpr std::size_t block_words = 8;
inline constexpr std::size_t block_samples = 28;
using Block = std::array<std::uint16_t, block_words>;
using Samples = std::array<std::int16_t, block_samples>;
struct History {
    std::int32_t recent{}, older{};
    bool operator==(const History &) const = default;
};

// A sample-bank codec, independent of SPU registers, guest addresses, DMA,
// voices, looping and the scheduler. The owner publishes a complete encoded
// block and carries its two predictor samples between calls. Header flags are
// deliberately left to that owner; this function only produces 28 PCM samples.
inline void decode(const Block &block, History &history, std::span<std::int16_t, block_samples> out) {
    constexpr std::int32_t filter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    const unsigned shift = block[0] & 15u;
    const unsigned predictor = std::min<unsigned>((block[0] >> 4) & 15u, 4);
    const auto residual = [shift](std::uint16_t word, unsigned lane) {
        const auto nibble = (word >> (lane * 4)) & 15u;
        const auto delta = (nibble < 8 ? std::int32_t(nibble) : std::int32_t(nibble) - 16) * 4096;
        return delta >> shift;
    };
    unsigned cursor = 0;
    // Predictor zero has no recurrence or saturation. Only the final pair
    // is history for the next block, including transitions to other filters.
    if (!predictor) {
        for (unsigned word = 1; word < block_words; ++word)
            for (unsigned lane = 0; lane < 4; ++lane)
                out[cursor++] = static_cast<std::int16_t>(residual(block[word], lane));
        history = {out[block_samples - 1], out[block_samples - 2]};
        return;
    }
    if (predictor == 1 && shift >= 4) {
        // With PCM16 history, floor((15*recent + 8)/16) is in [-30720,30719].
        // Residuals are in [-2048,1792], so the result cannot leave PCM16.
        // Establish that invariant on the first sample: a restored predictor
        // is an arbitrary int32 and must not be narrowed before the multiply.
        const auto first = ((15 * std::int64_t(history.recent) + 8) >> 4) + residual(block[1], 0);
        std::int32_t recent = static_cast<std::int32_t>(std::clamp<std::int64_t>(first, -32768, 32767));
        out[cursor++] = static_cast<std::int16_t>(recent);
        const auto advance = [&](std::uint16_t w, unsigned lane) {
            recent = ((15 * recent + 8) >> 4) + residual(w, lane);
            out[cursor++] = static_cast<std::int16_t>(recent);
        };
        for (unsigned lane = 1; lane < 4; ++lane) advance(block[1], lane);
        for (unsigned word = 2; word < block_words; ++word)
            for (unsigned lane = 0; lane < 4; ++lane) advance(block[word], lane);
        history = {out[block_samples - 1], out[block_samples - 2]};
        return;
    }
    for (unsigned word = 1; word < block_words; ++word) {
        for (unsigned lane = 0; lane < 4; ++lane) {
            // Widen before multiplication, including malformed restored
            // histories. Normal decoded histories remain signed 16-bit.
            const std::int64_t prediction = (std::int64_t(history.recent) * filter[predictor][0] +
                                            std::int64_t(history.older) * filter[predictor][1] + 32) >> 6;
            const auto sample = std::clamp<std::int64_t>(residual(block[word], lane) + prediction, -32768, 32767);
            history.older = history.recent;
            history.recent = static_cast<std::int32_t>(sample);
            out[cursor++] = static_cast<std::int16_t>(sample);
        }
    }
}

}
