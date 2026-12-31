#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace ps2::ee {
namespace bank_format {
inline constexpr std::size_t prefix = 16, stride = 12, limit = 64u << 20;

inline std::uint32_t word(std::span<const std::uint8_t> bytes, std::size_t at) {
    return std::uint32_t(bytes[at]) | std::uint32_t(bytes[at + 1]) << 8 |
           std::uint32_t(bytes[at + 2]) << 16 | std::uint32_t(bytes[at + 3]) << 24;
}
} // namespace bank_format

// Counterpart to tools/tkte_banks.py. paths[0] holds the header and the
// complement of the named banks. The adapter pins the exact header and
// authenticates the logical bytes; no paths are taken from the image.
// A zero expected_size delegates size policy (including flat fixtures) to
// validate_header. Structural checks apply even with a permissive validator.
inline std::vector<std::uint8_t> restore_banks(auto&& read, std::span<const std::string_view> paths,
        std::string_view magic, std::size_t expected_size, auto&& validate_header) {
    using namespace bank_format;
    if (paths.empty() || magic.size() != 8) throw std::runtime_error("invalid program bank schema");
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const auto previous = paths.first(i);
        if (paths[i].empty() || std::find(previous.begin(), previous.end(), paths[i]) != previous.end())
            throw std::runtime_error("invalid program bank name");
    }
    const auto memory = read(paths[0], limit + prefix);
    if (memory.size() < prefix || memory.size() > limit + prefix || std::memcmp(memory.data(), magic.data(), 8))
        throw std::runtime_error("invalid native program image");
    const std::size_t size = word(memory, 8), count = word(memory, 12);
    if (!size || size > limit || (expected_size && size != expected_size) ||
        count > (memory.size() - prefix) / stride || count > size)
        throw std::runtime_error("invalid program image dimensions");
    const auto header = prefix + count * stride;
    std::vector<std::size_t> sizes(paths.size());
    std::size_t cursor = 0, payload = size;
    for (auto pos = prefix; pos < header; pos += stride) {
        const auto id = word(memory, pos), offset = word(memory, pos + 4), length = word(memory, pos + 8);
        if (!id || id >= paths.size() || offset < cursor || offset > size || !length || length > size - offset)
            throw std::runtime_error("invalid program bank extent");
        cursor = offset + length;
        sizes[id] += length;
        payload -= length;
    }
    if (memory.size() != header + payload ||
        ((count || expected_size) && std::find(sizes.begin() + 1, sizes.end(), 0) != sizes.end()))
        throw std::runtime_error("program memory size or bank count mismatch");
    if (!validate_header(std::span<const std::uint8_t>(memory).first(header)))
        throw std::runtime_error("unsupported program image layout");
    if (!count) return {memory.begin() + prefix, memory.end()};

    std::vector<std::uint8_t> image(size);
    cursor = 0;
    auto at = header;
    for (auto pos = prefix; pos < header; pos += stride) {
        const auto offset = word(memory, pos + 4);
        std::memcpy(image.data() + cursor, memory.data() + at, offset - cursor);
        at += offset - cursor;
        cursor = offset + word(memory, pos + 8);
    }
    std::memcpy(image.data() + cursor, memory.data() + at, size - cursor);
    for (std::size_t i = 1; i < paths.size(); ++i) {
        const auto bank = read(paths[i], sizes[i]);
        if (bank.size() != sizes[i]) throw std::runtime_error("program bank size mismatch");
        std::size_t start = 0;
        for (auto pos = prefix; pos < header; pos += stride) {
            if (word(memory, pos) != i) continue;
            const auto length = word(memory, pos + 8);
            std::memcpy(image.data() + word(memory, pos + 4), bank.data() + start, length);
            start += length;
        }
    }
    return image;
}
} // namespace ps2::ee
