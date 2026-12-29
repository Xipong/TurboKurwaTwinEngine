#include "stretch_fixture.hpp"
#include <algorithm>
#include <array>
#include <cfenv>

namespace ps2_fixture {
void tone_block(std::uint64_t first, std::int16_t (&out)[64], ToneSample sample) {
    // Test simulations share the identical generator on one thread. Keep
    // a bounded absolute-index prefix; no phase folding or arithmetic changes.
    static std::array<std::int16_t, tone_cache_limit> cached;
    static std::size_t filled = 0;
    static ToneSample generator = sample;
    static int rounding = std::fegetround();
    const int mode = std::fegetround();
    if (sample != generator || mode != rounding) {
        filled = 0;
        generator = sample;
        rounding = mode;
    }
    if (first < tone_cache_limit) {
        const auto end = std::min<std::uint64_t>(first + 32, tone_cache_limit);
        while (filled < end) { cached[filled] = sample(filled); ++filled; }
    }
    for (unsigned i = 0; i < 32; ++i, ++first) {
        const auto v = first < filled ? cached[static_cast<std::size_t>(first)] : sample(first);
        out[i * 2] = out[i * 2 + 1] = v;
    }
}
}
