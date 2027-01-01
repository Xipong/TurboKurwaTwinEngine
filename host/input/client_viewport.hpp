#pragma once

#include "native_input_coordinates.hpp"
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
    ClientViewport scene{};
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
        return contains_pointer(scene, x, y);
    }
};

} // namespace desktop_input
