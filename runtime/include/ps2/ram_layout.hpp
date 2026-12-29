#pragma once

#include "ps2/cpu.hpp"
#include "ps2/ram_address.hpp"

#include <cassert>
#include <cstdint>
#include <cstring>

namespace ps2 {

inline constexpr std::uint32_t kRamSize = ram_address::kSize;
inline constexpr std::uint32_t kScratchpadBase = 0x70000000u;
inline constexpr std::uint32_t kScratchpadSize = 16u << 10;

extern std::uint8_t g_ram[];
extern std::uint8_t g_spr[];

} // namespace ps2
