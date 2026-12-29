#pragma once

#include "ps2/ui_coordinates.hpp"

namespace ps2::hud_geometry {
using ui_geometry::CanvasSpace;
using ui_geometry::Point;
using ui_geometry::RectD;

enum class Anchor { left, center, right };
struct Placement { Anchor anchor; double offset_x, offset_y; };

constexpr double anchor_fraction(Anchor anchor) noexcept {
    switch(anchor) {
    case Anchor::left: return 0.0;
    case Anchor::center: return 0.5;
    case Anchor::right: return 1.0;
    }
    return -1.0;
}

struct Transform {
    double sx{},sy{},tx{},ty{};
    bool valid() const noexcept {
        return std::isfinite(sx) && std::isfinite(sy) && std::isfinite(tx) && std::isfinite(ty) &&
            sx>0.0 && sy>0.0;
    }
    Point to_canvas(Point p) const noexcept {return {tx+p.x*sx,ty+p.y*sy};}
    Point to_source(Point p) const noexcept {return {(p.x-tx)/sx,(p.y-ty)/sy};}
    RectD to_canvas(RectD r) const noexcept {
        return {tx+r.left*sx,ty+r.top*sy,tx+r.right*sx,ty+r.bottom*sy};
    }
    RectD source_viewport(const CanvasSpace &space) const noexcept {
        return {-tx/sx,-ty/sy,(space.width-tx)/sx,(space.height-ty)/sy};
    }
};

// A 4:3 board occupies 1440x1080 logical units irrespective of the
// source storage lattice. Apply offsets after conversion to logical units.
template<int width, int height>
inline Transform resolve(const CanvasSpace &space, Placement placement) noexcept {
    static_assert(width > 0 && height > 0);
    const auto anchor = anchor_fraction(placement.anchor);
    if (!ui_geometry::valid(space) || anchor < 0 ||
        !std::isfinite(placement.offset_x) || !std::isfinite(placement.offset_y)) return {};
    constexpr auto board_width = ui_geometry::reference_height * 4 / 3;
    return {board_width / width, ui_geometry::reference_height / height,
            (space.width - board_width) * anchor + placement.offset_x, placement.offset_y};
}
} // namespace ps2::hud_geometry
