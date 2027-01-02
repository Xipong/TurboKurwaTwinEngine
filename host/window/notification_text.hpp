#pragma once

#include "window/notification_panel.hpp"

namespace quickmenu {

// One integer scale for the panel, margins and text. Keep a minimum of
// one pixel per cell: the caller decides how to handle oversized text.
inline int note_scale(int width, int height, int units_w, int units_h) {
    if (units_w <= 0 || units_h <= 0) return 0;
    return std::max(1, std::min({6, height / 240, int(std::int64_t(width) * 9 / 10) / units_w,
                                 (height - height / 20) / units_h}));
}

// Straight RGBA source-over. Preserve the integer rounding at each stage
// (including the destination-alpha term) when painting translucent glyphs.
inline std::uint32_t composite(std::uint32_t dest, std::uint32_t color, unsigned coverage) {
    const unsigned a = coverage * (color >> 24) / 255, da = dest >> 24;
    const unsigned outa = a + da * (255 - a) / 255;
    std::uint32_t out = outa << 24;
    if (outa) for (int shift : {0, 8, 16}) {
        const unsigned src = (color >> shift) & 255, dst = (dest >> shift) & 255;
        out |= ((src * a + dst * da * (255 - a) / 255) / outa) << shift;
    }
    return out;
}

// Coverage is 0..255 at the original glyph resolution. Average the source
// grid once per cell, before replication. A bitmap with no reduction uses
// the same clipping and scale as a packed, antialiased glyph.
inline void paint_glyph(Picture &picture, int x, int y, int width, int height, int divisor,
                        int scale, std::uint32_t color, auto coverage) {
    if (divisor <= 0 || scale <= 0) return;
    for (int row = 0; row < height / divisor; ++row) {
        for (int col = 0; col < width / divisor; ++col) {
            unsigned sum = 0;
            for (int dy = 0; dy < divisor; ++dy)
                for (int dx = 0; dx < divisor; ++dx)
                    sum += coverage(col * divisor + dx, row * divisor + dy);
            const unsigned alpha = sum / (divisor * divisor);
            if (!alpha) continue;
            const int left = x + col * scale, top = y + row * scale;
            if (alpha == 255 && (color >> 24) == 255) {
                picture.fill(left, top, scale, scale, color);
                continue;
            }
            for (int py = std::max(0, top); py < std::min(picture.height, top + scale); ++py) {
                for (int px = std::max(0, left); px < std::min(picture.width, left + scale); ++px) {
                    auto &dst = picture.rgba[std::size_t(py) * picture.width + px];
                    dst = composite(dst, color, alpha);
                }
            }
        }
    }
}

} // namespace quickmenu
