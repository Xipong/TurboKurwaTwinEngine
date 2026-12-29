#pragma once

#include "ps2/ram_address.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

namespace ps2::ee {

struct Segment { std::uint32_t at, offset, filesz, memsz; bool scratch; };

// The adapter may retire deferred writers only after every segment passed
// validation. Main RAM writes go through its publication API.
inline bool load_image(std::span<const std::uint8_t> data, std::uint32_t &entry,
                       std::uint32_t scratch_base, std::span<std::uint8_t> scratchpad,
                       auto prepare, auto clear, auto copy) {
    if (data.size() < 52 || std::memcmp(data.data(), "\x7f" "ELF", 4) != 0) return false;
    const auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, data.data() + o, 4); return v; };
    const auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, data.data() + o, 2); return v; };
    const auto scratch_size = static_cast<std::uint32_t>(scratchpad.size());
    const auto start = u32(24);
    const std::uint32_t phoff = u32(28);
    std::vector<Segment> segments;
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
        const bool scratch = (address >> 14) == (scratch_base >> 14);
        const std::uint32_t at = scratch ? address & (scratch_size - 1) : ram_address::physical(address);
        const std::uint32_t limit = scratch ? scratch_size : ram_address::kSize;
        // Some boot ELFs end with an empty segment wholly outside main RAM.
        // Preserve that admission rule; a segment with contents stays refused.
        if (!scratch && filesz == 0 && at >= ram_address::kSize) {
            std::fprintf(stderr, "[elf] segment %u (empty, %u bytes at 0x%08X) lies outside main memory: ignored\n", i, memsz, at);
            continue;
        }
        if (std::uint64_t{at} + std::max(memsz, filesz) > limit || std::uint64_t{offset} + filesz > data.size()) {
            std::fprintf(stderr, "[elf] damaged ELF: segment %u does not fit in the file or in %s\n", i, scratch ? "the scratchpad" : "memory");
            return false;
        }
        segments.push_back({at, offset, filesz, memsz, scratch});
    }
    prepare(std::span<const Segment>(segments));
    // Clear BSS first: a later overlapping BSS may span earlier code.
    for (const auto &[at, offset, filesz, memsz, local] : segments) {
        if (memsz <= filesz) continue;
        if (local) std::memset(scratchpad.data() + at + filesz, 0, memsz - filesz);
        else clear(at + filesz, memsz - filesz);
    }
    for (const auto &[at, offset, filesz, memsz, local] : segments) {
        if (!filesz) continue;
        if (local) std::memcpy(scratchpad.data() + at, data.data() + offset, filesz);
        else copy(at, data.data() + offset, filesz);
    }
    entry = start;
    return true;
}

} // namespace ps2::ee
