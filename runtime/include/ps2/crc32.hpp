#pragma once
#include <array>
#include <cstdint>
#include <span>

namespace ps2 {

inline std::uint32_t crc32(std::span<const std::uint8_t> bytes) noexcept {
    static constexpr auto table = [] {
        std::array<std::array<std::uint32_t, 256>, 8> entries{};
        for (std::uint32_t i = 0; i < entries[0].size(); ++i) {
            auto value = i;
            for (int bit = 0; bit < 8; ++bit)
                value = (value >> 1) ^ ((value & 1u) ? 0xedb88320u : 0u);
            entries[0][i] = value;
        }
        // Slice k is the contribution of one byte followed by k zero bytes.
        for (std::size_t k = 1; k < entries.size(); ++k)
            for (std::size_t i = 0; i < entries[k].size(); ++i) {
                const auto v = entries[k - 1][i];
                entries[k][i] = (v >> 8) ^ entries[0][v & 255u];
            }
        return entries;
    }();
    std::uint32_t value = 0xffffffffu;
    // Eight reflected CRC steps are linear in the old state and input.
    // XOR the state into the first four bytes in little-endian order,
    // then sum the eight positional contributions in GF(2).
    const auto first_word = [](auto b) {
        return std::uint32_t(b[0]) | (std::uint32_t(b[1]) << 8) |
               (std::uint32_t(b[2]) << 16) | (std::uint32_t(b[3]) << 24);
    };
    while (bytes.size() >= 8) {
        const auto v = value ^ first_word(bytes);
        value = table[7][v & 255u] ^ table[6][(v >> 8) & 255u] ^
                table[5][(v >> 16) & 255u] ^ table[4][v >> 24] ^
                table[3][bytes[4]] ^ table[2][bytes[5]] ^ table[1][bytes[6]] ^ table[0][bytes[7]];
        bytes = bytes.subspan(8);
    }
    if (bytes.size() >= 4) {
        const auto v = value ^ first_word(bytes);
        value = table[3][v & 255u] ^ table[2][(v >> 8) & 255u] ^
                table[1][(v >> 16) & 255u] ^ table[0][v >> 24];
        bytes = bytes.subspan(4);
    }
    for (auto byte : bytes)
        value = (value >> 8) ^ table[0][(value ^ byte) & 0xffu];
    return ~value;
}

}
