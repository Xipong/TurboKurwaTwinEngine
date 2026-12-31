#pragma once

#include "ps2/cpu.hpp"
#include "ps2/ram_address.hpp"

#include <cassert>
#include <cstdint>
#include <cstring>

namespace ps2 {

inline constexpr std::uint32_t kRamSize = ram_address::kSize;

extern std::uint8_t g_ram[];
extern std::uint8_t g_spr[];

} // namespace ps2
