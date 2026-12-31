#pragma once

#include "ps2/native_image.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

namespace ps2::ee {

inline bool install_regions(Program program, std::uint32_t &entry, std::size_t capacity,
                            std::span<std::uint8_t> scratchpad, auto prepare, auto clear, auto copy) {
    for (const auto &region : program.regions) {
        const auto limit = region.scratch ? scratchpad.size() : capacity;
        if (region.at > limit || region.extent() > limit - region.at) return false;
    }
    prepare(program.regions);
    // Zero tails first: an overlapping BSS may span earlier initializers.
    for (const auto &[at, initial, memsz, local] : program.regions) {
        if (memsz <= initial.size()) continue;
        const auto start = at + initial.size(), count = memsz - initial.size();
        if (local) std::memset(scratchpad.data() + start, 0, count);
        else clear(start, count);
    }
    for (const auto &[at, initial, memsz, local] : program.regions) {
        if (initial.empty()) continue;
        if (local) std::memcpy(scratchpad.data() + at, initial.data(), initial.size());
        else copy(at, initial.data(), initial.size());
    }
    entry = program.entry;
    return true;
}

inline bool load_image(Program program, std::uint32_t &entry,
                       std::span<std::uint8_t> scratchpad, auto prepare, auto clear, auto copy) {
    return install_regions(program, entry, ram_address::kSize, scratchpad, prepare, clear, copy);
}

// The adapter may retire deferred writers only after every segment passed
// validation. Main RAM writes go through its publication API.
inline bool load_image(std::span<const std::uint8_t> data, std::uint32_t &entry,
                       std::span<std::uint8_t> scratchpad,
                       auto prepare, auto clear, auto copy) {
    if (data.size() < 52 || std::memcmp(data.data(), "\x7f" "ELF", 4) != 0) return false;
    const auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, data.data() + o, 4); return v; };
    const auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, data.data() + o, 2); return v; };
    const auto start = u32(24);
    const std::uint32_t phoff = u32(28);
    std::vector<Region> regions;
    // Admit the complete image before retiring live owners or changing entry.
    // A bad later header must not leave an earlier segment partly installed.
    const auto stride = u16(42), count = u16(44);
    if (count && stride < 24) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint64_t ph = phoff + std::uint64_t{i} * stride;
        if (ph > data.size() || data.size() - ph < 24) {
            std::fprintf(stderr, "[elf] damaged ELF: program header %u lies past the end of the file\n", i);
            return false;
        }
        if (u32(ph) != 1) continue;
        const std::uint32_t address = u32(ph + 8), offset = u32(ph + 4);
        const std::uint32_t filesz = u32(ph + 16), memsz = u32(ph + 20);
        const auto placement = Placement::map(offset, filesz, address, memsz);
        if (placement.ignored()) {
            std::fprintf(stderr, "[elf] segment %u (empty, %u bytes at 0x%08X) lies outside main memory: ignored\n", i, memsz, placement.at);
            continue;
        }
        if (!placement.fits(data.size())) return false;
        regions.push_back({placement.at, data.subspan(offset, filesz), memsz, placement.scratch});
    }
    return load_image(Program{start, regions}, entry, scratchpad, prepare, clear, copy);
}

} // namespace ps2::ee
