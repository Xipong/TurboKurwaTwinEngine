#pragma once

#include <cstddef>
#include <cstdint>

namespace ps2_fixture {
// The caller supplies the original, unmodified sample generator. The helper
// only caches its returned values and interleaves them into one stereo block.
inline constexpr std::size_t tone_cache_limit = 1u << 20;
using ToneSample = std::int16_t (*)(std::uint64_t);
void tone_block(std::uint64_t first, std::int16_t (&out)[64], ToneSample sample);
}
