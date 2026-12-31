#pragma once

#include "ps2/ram_address.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace ps2::ee {

// Borrowed initializers must remain valid through publication and must not
// alias their destinations. Offsets are relative to the supplied arenas.
struct Region {
    std::uint32_t at;
    std::span<const std::uint8_t> initial;
    std::uint32_t memsz;
    bool scratch;
    std::size_t extent() const { return std::max<std::size_t>(initial.size(), memsz); }
};
struct Program {
    std::uint32_t entry;
    std::span<const Region> regions;
};

// Generated with the dispatch table. File coordinates reference the logical
// source, never pointers or filenames from an installed manifest.
struct Placement {
    std::uint32_t offset, filesz, at, memsz;
    bool scratch;

    static constexpr Placement map(std::uint32_t offset, std::uint32_t filesz,
                                   std::uint32_t va, std::uint32_t memsz) {
        const bool local = va >= kScratchpadBase && va - kScratchpadBase < kScratchpadSize;
        return {offset, filesz, local ? va - kScratchpadBase : ram_address::physical(va), memsz, local};
    }
    // Retail images can end in a zero-file-size segment outside main RAM.
    constexpr bool ignored() const { return !scratch && !filesz && at >= ram_address::kSize; }
    constexpr bool fits(std::size_t bytes) const {
        const auto limit = scratch ? kScratchpadSize : ram_address::kSize;
        return offset <= bytes && filesz <= bytes - offset && at <= limit && std::max(filesz, memsz) <= limit - at;
    }
};

struct BoundImage {
    std::uint32_t entry;
    std::vector<Region> regions;
    Program program() const & { return {entry, regions}; }
    Program program() const && = delete;
};

struct ImageLayout {
    std::uint32_t entry;
    std::size_t source_size;
    std::span<const Placement> segments;

    // The adapter authenticates and retains the backing bytes. Binding only
    // creates views; the compiled mapping is independent of the file header.
    std::optional<BoundImage> bind(std::span<const std::uint8_t> bytes) const {
        if (bytes.size() != source_size || segments.empty()) return std::nullopt;
        BoundImage image{entry, {}};
        image.regions.reserve(segments.size());
        for (const auto &s : segments) {
            if (!s.fits(bytes.size())) return std::nullopt;
            image.regions.push_back({s.at, bytes.subspan(s.offset, s.filesz), s.memsz, s.scratch});
        }
        return image;
    }
};

ImageLayout compiled_image(); // defined by eerecomp in table.cpp

} // namespace ps2::ee
