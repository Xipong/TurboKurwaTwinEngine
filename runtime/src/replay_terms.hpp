#pragma once

#include "ps2/cpu.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace ps2::quick {

constexpr unsigned kCheckEvery = 15;
constexpr unsigned kSlices = 64;
constexpr std::uint64_t kMul = 0x9E3779B97F4A7C15ull;

inline std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
    h = (h ^ v) * kMul;
    return h ^ (h >> 29);
}

// four independent lanes (a multiply each) so that a slice of memory costs a fraction of a millisecond
inline std::uint64_t hash_bytes(const void *data, std::size_t bytes) {
    const std::uint8_t *p = static_cast<const std::uint8_t *>(data);
    std::uint64_t h[4] = {1, 2, 3, 4};
    std::size_t i = 0;
    for (; i + 32 <= bytes; i += 32) {
        std::uint64_t w[4];
        std::memcpy(w, p + i, 32);
        for (int k = 0; k < 4; ++k) {
            h[k] = (h[k] ^ w[k]) * kMul;
            h[k] ^= h[k] >> 31;
        }
    }
    std::uint64_t r = bytes;
    for (; i < bytes; ++i) r = mix(r, p[i]);
    return mix(mix(mix(mix(r, h[0]), h[1]), h[2]), h[3]);
}

// The EE captures these terms at the same VBlank as the RAM slice.
// The writer can finish that slice later without borrowing live registers.
using ReplayTerms = std::array<std::uint64_t, 9>;

inline ReplayTerms capture_replay_terms(const Cpu &cpu, std::span<const std::uint8_t> scratchpad,
                                        std::uint64_t cycles, std::uint64_t frame) {
    return {hash_bytes(scratchpad.data(),scratchpad.size()), hash_bytes(cpu.r,sizeof cpu.r),
            hash_bytes(&cpu.hi,sizeof cpu.hi), hash_bytes(&cpu.lo,sizeof cpu.lo),
            hash_bytes(cpu.f,sizeof cpu.f), cpu.sa, cpu.pc & ~kUnwind, cycles, frame};
}

inline std::uint64_t finish_replay_digest(std::uint64_t digest, const ReplayTerms &terms) {
    for (const auto term : terms) digest = mix(digest, term);
    return digest;
}

inline std::uint32_t replay_checkpoint(std::uint64_t chain) {
    return static_cast<std::uint32_t>(chain ^ (chain >> 32));
}

} // namespace ps2::quick
