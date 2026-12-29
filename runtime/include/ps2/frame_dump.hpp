#pragma once
#include "ps2/os.hpp"
#include "ps2/rgb.hpp"
#include <cstdio>
#include <string>

namespace ps2 {
// Numbered dumps may replace an earlier capture of this frame. The adapter
// supplies the selected source number and a scratch RGBA buffer we can pack.
inline bool write_frame_dump(const std::string &directory, std::uint64_t frame,
                             std::vector<std::uint32_t> &rgba, std::uint32_t width, std::uint32_t height) {
    if (directory.empty() || !valid_frame_size(rgba, width, height)) {
        std::fprintf(stderr, "[capture] invalid dump request for frame %llu\n", static_cast<unsigned long long>(frame));
        return false;
    }
    char name[sizeof("/frame_18446744073709551615.ppm")];
    std::snprintf(name, sizeof name, "/frame_%05llu.ppm", static_cast<unsigned long long>(frame));
    std::FILE *file = os::open(directory + name, "wb");
    if (!file) {
        std::fprintf(stderr, "[capture] cannot open %s%s\n", directory.c_str(), name);
        return false;
    }
    const bool ok = std::fprintf(file, "P6\n%u %u\n255\n", width, height) > 0 &&
                    std::fwrite(compact_rgb(rgba), 3, rgba.size(), file) == rgba.size();
    if (std::fclose(file) != 0 || !ok) {
        std::fprintf(stderr, "[capture] cannot write %s\n", name);
        return false;
    }
    return true;
}
} // namespace ps2
