#include "ps2/font_raster.hpp"
#ifdef _WIN32
#include "ps2/font_gdi.hpp"
#endif

#include <cassert>
#include <climits>

namespace {
using namespace ps2::font;

// A deterministic outline provider, including a transparent one-pixel apron.
struct Face {
    int index(unsigned scalar) const { return scalar == U'?' ? 0 : int(scalar); }
    float scale(unsigned em) const { return float(em) / 128; }
    int advance(int index) const { return index == U'!' ? 0 : 35; }
    Box box(int index, float scale) const {
        assert(index != U' ' && scale > 0);
        if (index == U'#') return {0, 0, INT_MAX, 5};
        return {-2, -4, 3, 0};
    }
    void render(int index, float, int w, int h, std::span<std::uint8_t> dest) const {
        assert(w == 5 && h == 4 && dest.size() == 20);
        if (index == U'-') return;
        dest[w + 1] = 1;
        dest[w + 2] = 127;
        dest[2 * w + 2] = 128;
        dest[2 * w + 3] = 255;
    }
};

void outlines() {
    const Font font(Face{}, 60, 80);
    const auto g = font.rasterize_pixels(U'A', 15, false);
    assert(g.x == -1 && g.y == -3 && g.width == 3 && g.height == 2);
    assert(g.advance == 263 && g.advance_pixels() == 4);
    assert(g.alpha == Mask({1, 127, 0, 0, 128, 255}));
    const auto space = font.rasterize_pixels(U' ', 16, true);
    assert(space.alpha.empty() && !space.width && !space.height && space.advance == 280);
    for (char32_t c : {U'?', U'!', U'#', U'-', U'X'}) {
        try {
            (void)font.rasterize_pixels(c, c == U'X' ? 61 : 16, c == U'?');
            assert(false && "missing glyph, zero advance, invalid box, missing ink or oversize em");
        } catch (const std::runtime_error &) {}
    }
}

void tiles() {
    Tile<4> high;
    Tile<2> low;
    const Mask ink{255, 0, 0, 0, 9, 9};
    const Bitmap src{ink, 3, 2, 3};
    // Two samples of 9 integrate to 0; averaging their rounded nibbles would give 1.
    assert((pack_alpha4<4, 2>(src, 1, 0, high, &low)));
    assert(high == Tile<4>({0xf0, 0, 0, 0x11, 0, 0, 0, 0}));
    assert(low == Tile<2>({4, 0}));
    assert(!pack_alpha4<4>(src, -1, 0, high));
    assert(!pack_alpha4<4>(src, 2, 0, high));
    assert(!pack_alpha4<4>(src, 0, 3, high));
    assert(!pack_alpha4<4>({ink, 3, 2, 4}, 0, 0, high));
    const Mask gray{0, 32, 64, 255, 63, 1, 31, 255};
    assert(pack_alpha4<4>({gray, 3, 2, 4, 64}, 0, 2, high));
    assert(high == Tile<4>({0, 0, 0, 0, 0x80, 0x0f, 0x0f, 0x07}));
    assert(!pack_alpha4<4>({gray, 4, 2, 4, 64}, 0, 0, high));
    assert(high == Tile<4>{});
}

void masks() {
    const Mask ink{11, 0, 0, 0, 63, 0, 0, 0, 255, 0, 0, 1, 0, 0, 0};
    for (int r : {0, 1, 2, 3, 4, 5, INT_MAX}) {
        const auto mask = dilate(ink, 5, 3, r);
        for (int i = 0; i < 15; ++i) {
            std::uint8_t expected = 0;
            for (int j = 0; j < 15; ++j) {
                const int dx = i % 5 - j % 5, dy = i / 5 - j / 5;
                if (dx * dx + dy * dy <= std::int64_t(r) * r)
                    expected = std::max(expected, ink[j]);
            }
            assert(mask[i] == expected);
        }
    }
}
} // namespace

int main() {
    outlines();
    tiles();
    masks();
}
