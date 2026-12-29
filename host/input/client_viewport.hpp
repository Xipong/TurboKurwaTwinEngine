#pragma once

#include "ps2/video_geometry.hpp"
#include <cstdint>

namespace desktop_input {

struct WindowGeometry {
    int width{}, height{}, pixels_w{}, pixels_h{};
    bool operator==(const WindowGeometry &) const = default;
};

// SDL events use client coordinates. Hit-test the drawable's actual fitted
// pixels, including at a fractional DPI, instead of fitting the client twice.
struct InputViewport {
    WindowGeometry geometry{};
    ps2::native_video::Rect scene{};
    std::uint64_t revision{};
    bool wide{}, allowed{};

    constexpr bool update(WindowGeometry next, bool widescreen, bool game_allowed, auto fit_pixels) {
        if (revision && next == geometry && wide == widescreen && allowed == game_allowed) return false;
        ++revision;
        geometry = next;
        wide = widescreen;
        allowed = game_allowed;
        const auto [w, h, pw, ph] = next;
        scene = ps2::native_video::client_viewport(fit_pixels(pw, ph, wide), pw, ph, w, h);
        return true;
    }

    constexpr bool contains(int x, int y) const {
        return x >= scene.x && x < scene.x + scene.width && y >= scene.y && y < scene.y + scene.height;
    }
};

} // namespace desktop_input
