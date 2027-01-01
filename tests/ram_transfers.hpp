#pragma once
#include "../runtime/src/ee/program_memory.hpp"

// The direct and deferred mappings must agree at the final byte, and a
// RAM-to-RAM copy must keep its source shadowed even when the spans overlap.
inline int check_ram_transfers() {
    using namespace ps2;
    if (!ram_policy::group_ram_writes(kRamSize - 1, 1) ||
        ram_policy::group_ram_writes(kRamSize - 1, 2) ||
        ram_policy::group_ram_writes(0, 0) || ram_policy::group_ram_writes(~0u, 2)) return 25;
    if (snapshot_deferred_ram_region(kRamSize - 1, 1)) return 20;
    try {
        (void)snapshot_deferred_ram_region(kRamSize - 1, 2);
        return 21;
    } catch (const std::out_of_range &) {}
    bool replaced = false;
    replace_ram_image([&](auto *ram, auto bytes) {
        replaced = ram == ram_identity() && bytes == kRamSize;
    });
    if (!replaced) return 24;
    constexpr std::array<std::uint8_t, 9> input{0,1,2,3,4,5,6,7,8};
    constexpr auto base = kRamSize - input.size();
    copy_to_ram(base, input.data(), input.size());
    copy_to_ram(base + 2, ram_access_range(base, 6), 6);
    constexpr std::array<std::uint8_t, 9> moved{0,1,0,1,2,3,4,5,8};
    if (std::memcmp(ram_access_range(base, moved.size()), moved.data(), moved.size())) return 22;
    copy_to_ram(base, ram_access_range(base + 2, 6), 6);
    constexpr std::array<std::uint8_t, 9> back{0,1,2,3,4,5,4,5,8};
    if (std::memcmp(ram_access_range(base, back.size()), back.data(), back.size())) return 23;

    // Both mappings use the same validated boot path. Overlay keeps bytes
    // outside the destination, replacement clears both physical arenas.
    struct Hooks {} hooks;
    ee::Region regions[]{{16, input, 10, false}, {16, input, 10, true}};
    std::uint32_t entry = 0;
    g_spr[15] = g_ram[15] = g_spr[25] = g_ram[25] = 77;
    for (auto mode : {ee::ImageMode::overlay, ee::ImageMode::replace}) {
        if (!ee::install_program(ee::Program{16, regions}, entry, hooks, mode) || entry != 16) return 26;
        for (auto *arena : {g_ram, g_spr}) {
            if (arena[15] != (mode == ee::ImageMode::overlay ? 77 : 0) || arena[25] ||
                std::memcmp(arena + 16, input.data(), input.size())) return 27;
        }
    }
    return 0;
}
