#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ps2::font {
using Mask = std::vector<std::uint8_t>;

// Exact circular maximum on the dense alpha grid. Moving from the pole
// of the disk toward its centre only widens the horizontal chord. Each
// horizontal offset is merged once per input row, regardless of radius.
inline Mask dilate(const Mask &ink, int width, int height, int radius) {
    if (width < 0 || height < 0 || radius < 0 || std::uint64_t(width) * height != ink.size())
        throw std::invalid_argument("font mask dimensions");
    if (ink.empty() || !radius) return ink;
    Mask result(ink.size());
    Mask chord(width);
    const auto merge = [](std::span<std::uint8_t> dst, std::span<const std::uint8_t> src) {
        for (std::size_t x = 0; x < src.size(); ++x)
            dst[x] = std::max(dst[x], src[x]);
    };
    const auto output = [&](int y) { return std::span(result).subspan(std::size_t(y) * width, width); };
    for (int y = 0; y < height; ++y) {
        const auto row = std::span(ink).subspan(std::size_t(y) * width, width);
        std::copy(row.begin(), row.end(), chord.begin());
        int dx = 0;
        for (int dy = std::min(radius, height - 1); dy >= 0; --dy) {
            const auto limit = std::int64_t(radius) * radius - std::int64_t(dy) * dy;
            while (dx + 1 < width && std::int64_t(dx + 1) * (dx + 1) <= limit) {
                ++dx;
                merge(std::span(chord).subspan(dx), row.first(width - dx));
                merge(std::span(chord).first(width - dx), row.subspan(dx));
            }
            if (y >= dy) merge(output(y - dy), chord);
            if (dy && dy < height - y) merge(output(y + dy), chord);
        }
    }
    return result;
}

struct Bitmap {
    std::span<const std::uint8_t> alpha;
    unsigned width, height, stride;
    unsigned maximum = 255;
};

struct Glyph {
    int x{}, y{}, advance{}; // trimmed origin relative to the pen; advance in 26.6 pixels
    unsigned width{}, height{};
    Mask alpha;

    int advance_pixels() const { return (advance + 32) / 64; }
    Bitmap bitmap() const { return {alpha, width, height, width}; }
};

struct Box { int left, top, right, bottom; };

// A face supplies native outline operations, not layout or pixel policy. For
// backends borrowing a font buffer, keep the authenticated bytes alive and
// unchanged until the last use of the face.
template<class Face>
class Font {
public:
    Font(Face face, int max_em, int max_extent)
        : face_(std::move(face)), max_em_(max_em), extent_(max_extent) {
        if (max_em < 1 || max_extent < 1 || max_extent > 0x7fff)
            throw std::invalid_argument("font raster limits");
    }

    // Blank scalars must have a real index and advance, but need no ink.
    Glyph rasterize_pixels(unsigned codepoint, unsigned em_pixels, bool blank) const {
        if (!em_pixels || em_pixels > unsigned(max_em_))
            throw std::runtime_error("font glyph coverage");
        const int index = face_.index(codepoint);
        if (index <= 0) throw std::runtime_error("font glyph coverage");
        const float scale = face_.scale(em_pixels);
        const float advance = float(face_.advance(index)) * scale * 64;
        if (!(scale > 0 && advance >= 0.5f && advance < extent_ * 64 + 0.5f))
            throw std::runtime_error("font glyph advance");
        Glyph result;
        result.advance = int(std::lround(advance));
        if (blank) return result;

        const auto [x0, y0, x1, y1] = face_.box(index, scale);
        if (x0 < -extent_ || x0 > extent_ || y0 < -extent_ || y0 > extent_ ||
            x1 <= x0 || x1 > x0 + extent_ || y1 <= y0 || y1 > y0 + extent_)
            throw std::runtime_error("font glyph bounds");
        const int width = x1 - x0, height = y1 - y0;
        Mask coverage(std::size_t(width) * height);
        face_.render(index, scale, width, height, coverage);
        int left = width, top = height, right = 0, bottom = 0;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                if (!coverage[std::size_t(y) * width + x]) continue;
                left = std::min(left, x); top = std::min(top, y);
                right = std::max(right, x + 1); bottom = std::max(bottom, y + 1);
            }
        }
        if (left >= right || top >= bottom) throw std::runtime_error("font missing ink");
        result.x = x0 + left;
        result.y = y0 + top;
        result.width = unsigned(right - left);
        result.height = unsigned(bottom - top);
        result.alpha.reserve(std::size_t(result.width) * result.height);
        for (int y = top; y < bottom; ++y) {
            const auto row = coverage.begin() + std::size_t(y) * width;
            result.alpha.insert(result.alpha.end(), row + left, row + right);
        }
        return result;
    }

private:
    Face face_;
    int max_em_, extent_;
};

template<unsigned Side>
using Tile = std::array<std::uint8_t, Side * (Side / 2)>;

// Even columns occupy the low nibble. A reduced tile integrates raw samples,
// including the zero padding around the glyph, before the one rounding step.
template<unsigned Side, unsigned Density = 1>
bool pack_alpha4(Bitmap src, int left, int top, Tile<Side> &out,
                 Tile<Side / Density> *reduced = nullptr) {
    static_assert(Side > 0 && Side <= 32768 && Side % (2 * Density) == 0);
    static_assert(Density <= 1024); // 255 * density^2 * 15 fits in uint32_t
    constexpr unsigned low = Side / Density;
    if (left < 0 || top < 0 || unsigned(left) > Side || unsigned(top) > Side ||
        src.width > Side - left || src.height > Side - top || src.stride < src.width ||
        std::uint64_t(src.stride) * src.height > src.alpha.size() ||
        !src.maximum || src.maximum > 255) return false;
    out.fill(0);
    std::array<unsigned, (Density > 1 ? low * low : 0)> sums{};
    for (unsigned row = 0; row < src.height; ++row) {
        const unsigned y = top + row;
        for (unsigned col = 0; col < src.width; ++col) {
            const unsigned x = left + col;
            const unsigned sample = src.alpha[std::size_t(row) * src.stride + col];
            if (sample > src.maximum) { out.fill(0); return false; }
            const auto nibble = (sample * 15 + src.maximum / 2) / src.maximum;
            out[y * (Side / 2) + x / 2] |= std::uint8_t(nibble << ((x & 1) * 4));
            if constexpr (Density > 1) sums[(y / Density) * low + x / Density] += sample;
        }
    }
    if constexpr (Density > 1) {
        if (reduced) {
            reduced->fill(0);
            const unsigned maximum = src.maximum * Density * Density;
            for (unsigned i = 0; i < sums.size(); ++i) {
                const auto nibble = (sums[i] * 15 + maximum / 2) / maximum;
                (*reduced)[i / 2] |= std::uint8_t(nibble << ((i & 1) * 4));
            }
        }
    } else if (reduced) *reduced = out;
    return true;
}
} // namespace ps2::font
