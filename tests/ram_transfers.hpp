#pragma once

// The direct and deferred mappings must agree at the final byte, and a
// RAM-to-RAM copy must keep its source shadowed even when the spans overlap.
inline int check_ram_transfers() {
    using namespace ps2;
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
    return std::memcmp(ram_access_range(base, back.size()), back.data(), back.size()) ? 23 : 0;
}
