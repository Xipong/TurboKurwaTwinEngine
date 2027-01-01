#pragma once

#include "ps2/crc32.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace ps2::state {

// The adapter binds an immutable initializer for the lifetime of the checkpoint.
// Its identity is part of the adapter's admission contract, never a pointer on disk.
struct MemorySeed {
    std::uint32_t at{};
    std::span<const std::uint8_t> initial{};
};

namespace detail {
// Omitted pages come from the initializer or zero, never from a previous save.
// The live region, not untrusted input, determines the directory allocation.
class MemoryPages {
    static constexpr std::size_t page = 4096;
    MemorySeed seed_;
    std::vector<std::uint8_t> mask_;

    std::span<const std::uint8_t> initial(std::size_t at) const {
        if (at < seed_.at || at - seed_.at >= seed_.initial.size()) return {};
        return seed_.initial.subspan(at - seed_.at).first(std::min(page, seed_.initial.size() - (at - seed_.at)));
    }

public:
    MemoryPages(std::size_t size, MemorySeed seed) : seed_(seed) {
        if (size > UINT32_MAX || size % page || seed.at % page || seed.at > size || seed.initial.size() > size - seed.at)
            throw std::runtime_error("invalid checkpoint memory layout");
        mask_.resize((size / page + 7) / 8);
    }

    void measure(std::span<const std::uint8_t> data) {
        static constexpr std::uint8_t zeros[page]{};
        for (std::size_t i = 0; i < data.size() / page; ++i) {
            const auto *p = data.data() + i * page;
            const auto base = initial(i * page);
            if ((!base.empty() && std::memcmp(p, base.data(), base.size())) ||
                std::memcmp(p + base.size(), zeros, page - base.size()))
                mask_[i / 8] |= 1u << (i % 8);
        }
    }

    std::size_t directory(auto &stream, std::size_t size) {
        auto extent = static_cast<std::uint32_t>(size), offset = seed_.at;
        auto length = static_cast<std::uint32_t>(seed_.initial.size());
        auto checksum = stream.saving() ? crc32(mask_) : 0u;
        stream.fields(extent, offset, length, checksum);
        stream.bytes(mask_.data(), mask_.size());
        const auto tail = size / page % 8;
        if (extent != size || offset != seed_.at || length != seed_.initial.size() ||
            (tail && (mask_.back() >> tail)) || (stream.loading() && crc32(mask_) != checksum))
            throw std::runtime_error("checkpoint memory directory mismatch");
        std::size_t count = 0;
        for (auto bits : mask_) count += std::popcount(bits);
        return count * page;
    }

    void transfer(auto &stream, std::span<std::uint8_t> data) const {
        if (stream.saving()) {
            // Zero mask bytes certify eight omitted pages; full bytes certify
            // eight adjacent literals. Concatenating the literal pages does not
            // change their wire bytes. Avoid a single huge append to a cold
            // Writer: the very next tag can otherwise double its allocation.
            const auto pages = data.size() / page;
            auto literal = [&](std::size_t i) { return mask_[i / 8] & (1u << (i % 8)); };
            std::size_t i = 0;
            while (i < pages) {
                if (i % 8 == 0 && !mask_[i / 8]) {
                    i += 8;
                } else if (!literal(i)) {
                    ++i;
                } else {
                    const auto first = i++;
                    const auto stop = std::min(pages, first + 256);
                    while (i < stop && literal(i))
                        i += i % 8 == 0 && stop - i >= 8 && mask_[i / 8] == 0xff ? 8 : 1;
                    stream.bytes(data.data() + first * page, (i - first) * page);
                }
            }
            return;
        }
        for (std::size_t i = 0; i < data.size() / page; ++i) {
            auto *p = data.data() + i * page;
            if (mask_[i / 8] & (1u << (i % 8))) {
                stream.bytes(p, page);
            } else {
                const auto base = initial(i * page);
                if (!base.empty()) std::memcpy(p, base.data(), base.size());
                std::memset(p + base.size(), 0, page - base.size());
            }
        }
    }
};
} // namespace detail
} // namespace ps2::state
