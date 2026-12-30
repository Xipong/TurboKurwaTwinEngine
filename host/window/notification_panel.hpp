#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace quickmenu {

constexpr std::uint32_t rgba(unsigned r, unsigned g, unsigned b, unsigned a) {
    return r | g << 8 | b << 16 | a << 24;
}
inline constexpr auto kPanel = rgba(12, 14, 20, 215);
inline constexpr auto kFrame = rgba(96, 104, 124, 255);
inline constexpr auto kTitle = rgba(240, 200, 110, 255);

// Straight RGBA, red in the low byte. Placement is in window pixels.
// Each host measures its own glyphs and selects the scale before painting.
struct Picture {
    std::vector<std::uint32_t> rgba;
    int width = 0, height = 0, x = 0, y = 0;

    void fill(int left, int top, int w, int h, std::uint32_t color) {
        const int x0 = std::max(0, left), y0 = std::max(0, top);
        const int x1 = std::min(width, left + w), y1 = std::min(height, top + h);
        if (x0 >= x1) return;
        for (int j = y0; j < y1; ++j)
            std::fill(rgba.begin() + j * width + x0, rgba.begin() + j * width + x1, color);
    }

    void panel(int window_width, int window_height, int units_w, int units_h, int scale) {
        width = units_w * scale;
        height = units_h * scale;
        x = std::max(0, (window_width - width) / 2);
        y = std::max(0, window_height / 20);
        rgba.assign(static_cast<std::size_t>(width) * height, kPanel);
        const int frame = std::max(1, scale / 2);
        fill(0, 0, width, frame, kFrame);
        fill(0, height - frame, width, frame, kFrame);
        fill(0, 0, frame, height, kFrame);
        fill(width - frame, 0, frame, height, kFrame);
    }
};

} // namespace quickmenu
