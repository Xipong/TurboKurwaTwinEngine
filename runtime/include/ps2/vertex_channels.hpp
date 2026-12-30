#pragma once

#include <cstdint>
#include <span>

namespace ps2::mesh {

// A packed vertex takes the low byte of each word, including negative
// or overflowing fixed-point inputs. Saturation belongs to the material.
constexpr std::uint32_t pack_rgba8(std::span<const std::uint32_t,4> words) noexcept {
    return (words[0]&255u) | ((words[1]&255u)<<8) | ((words[2]&255u)<<16) | (words[3]<<24);
}

// Keep the original load order and address translation at the caller.
template<class ReadWord>
inline std::uint32_t read_rgba8(std::uint32_t address,ReadWord read) {
    const std::uint32_t words[]{read(address),read(address+4),read(address+8),read(address+12)};
    return pack_rgba8(words);
}

} // namespace ps2::mesh
