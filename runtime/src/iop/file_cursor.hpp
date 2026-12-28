#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace ps2::iop::io {

inline constexpr int kFirstFile = 3, kFileLimit = 64;
inline constexpr std::string_view romver_name = "rom0:ROMVER";
inline constexpr std::uint32_t max_path = 4096;

constexpr auto rom_version(char region) {
    constexpr std::string_view version = "0220EC20060210\n";
    std::array<char, version.size()> bytes{};
    std::copy(version.begin(), version.end(), bytes.begin());
    bytes[4] = region;
    return bytes;
}

// Size is an IOP 32-bit file extent. Clamp the signed offset before
// adding the base, including INT64_MAX and INT64_MIN seek requests.
struct FileCursor {
    std::uint64_t position{};

    std::int64_t seek(std::uint32_t size, std::int64_t offset, int whence) {
        const std::int64_t base = whence == 1 ? position : whence == 2 ? size : 0;
        const auto target = base + std::clamp<std::int64_t>(offset, -base, size - base);
        position = static_cast<std::uint64_t>(target);
        return target;
    }

    int read_extent(std::uint32_t size, std::uint32_t requested, auto &&publish) {
        if (position >= size || !requested) return 0;
        const auto count = static_cast<std::uint32_t>(std::min<std::uint64_t>(requested, size - position));
        publish(count); // The sink can fail. The next read must start at the same byte.
        position += count;
        return static_cast<int>(count);
    }

    void validate(int fd, std::uint32_t size) const {
        if (fd < kFirstFile || fd >= kFileLimit || position > size)
            throw std::runtime_error("invalid file descriptor");
    }
};

} // namespace ps2::iop::io
