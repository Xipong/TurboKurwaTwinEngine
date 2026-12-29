#pragma once

#include "ps2/disc.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace optical_fixture {
namespace disc = ps2::disc;

// ---- ISO 9660 (ECMA-119): a primary volume descriptor at sector 16, directory records of 33 bytes plus the name ----

constexpr std::uint32_t kSectors = 64;

inline std::vector<std::uint8_t> image(std::uint32_t root_lba, std::uint32_t root_size, std::uint32_t sectors = kSectors) {
    std::vector<std::uint8_t> img(sectors * disc::kSector);
    std::uint8_t *pvd = img.data() + 16 * disc::kSector;
    std::memcpy(pvd, "\x01" "CD001\x01", 7);
    std::memcpy(pvd + 80, &sectors, 4);          // volume space size: no second layer to look for
    std::memcpy(pvd + 156 + 2, &root_lba, 4);     // the root directory record: extent ...
    std::memcpy(pvd + 156 + 10, &root_size, 4);   // ... and data length
    return img;
}

inline void write32(std::vector<std::uint8_t> &img, std::size_t at, std::uint32_t value) {
    std::memcpy(img.data() + at, &value, sizeof value);
}

// Writes one directory record at byte `at` and returns the offset after it.
inline std::size_t record(std::vector<std::uint8_t> &img, std::size_t at, std::uint32_t lba, std::uint32_t size, bool dir, const std::string &name,
                   int length_override = -1) {
    const std::size_t length = (33 + name.size() + 1) & ~std::size_t{1};
    img[at] = static_cast<std::uint8_t>(length_override >= 0 ? length_override : length);
    write32(img, at + 2, lba);
    write32(img, at + 10, size);
    img[at + 25] = dir ? 2 : 0;
    img[at + 32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(img.data() + at + 33, name.data(), name.size());
    return at + length;
}

inline std::size_t dots(std::vector<std::uint8_t> &img, std::size_t at, std::uint32_t self, std::uint32_t parent) {
    at = record(img, at, self, disc::kSector, true, std::string(1, '\0'));
    return record(img, at, parent, disc::kSector, true, std::string(1, '\1'));
}

inline bool open_image(const std::vector<std::uint8_t> &img, const char *name) {
    return disc::open(name, img.size(), [img](std::uint64_t offset, void *out, std::size_t bytes) -> std::size_t {
        if (offset >= img.size()) return 0;
        const std::size_t n = std::min<std::size_t>(bytes, img.size() - offset);
        std::memcpy(out, img.data() + offset, n);
        return n;
    });
}

} // namespace optical_fixture
