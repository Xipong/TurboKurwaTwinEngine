#pragma once

#include "ps2/video_geometry.hpp"
#include <cstdint>

namespace desktop_input {

using ClientViewport = ps2::native_video::Rect;

// Subtract in the wider domain: neither the relative position nor a client
// rectangle's right edge need fit in int for synthetic input.
constexpr bool contains_pointer(ClientViewport viewport, int x, int y) {
    const auto dx = std::int64_t(x) - viewport.x;
    const auto dy = std::int64_t(y) - viewport.y;
    return dx >= 0 && dy >= 0 && dx < viewport.width && dy < viewport.height;
}

// Half-open 16-bit transport coordinates, floored. A miss leaves both outputs intact.
constexpr bool normalize_pointer(ClientViewport viewport, int x, int y, int &nx, int &ny) {
    if (!contains_pointer(viewport, x, y)) return false;
    nx = int((std::int64_t(x) - viewport.x) * 65536 / viewport.width);
    ny = int((std::int64_t(y) - viewport.y) * 65536 / viewport.height);
    return true;
}

} // namespace desktop_input
