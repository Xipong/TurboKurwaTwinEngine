#pragma once
// Native presentation sizing shared by the launcher and runtime.
#include "ps2/presentation_blit.hpp"
#include <cstdint>
#include <string_view>

namespace ps2::native_video {
constexpr int kMaxScale = 6;
constexpr int kMaxClientDimension = 2147483647; // SDL's signed int input, NOT a device capability promise.

inline bool decimal(std::string_view text, int maximum, int &out) {
    if (text.empty()) return false;
    int value = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        const int digit = ch - '0';
        if (maximum < digit || value > (maximum - digit) / 10) return false;
        value = value * 10 + digit;
    }
    if (value < 1 || value > maximum) return false;
    out = value;
    return true;
}

inline bool scale(const char *text, int &out) {
    if (!text) { out = 1; return true; }
    return decimal(text, kMaxScale, out);
}

// Render resolution always follows the native percentage contract.
inline bool render_percent(const char *text, int &out) {
    if (!text) { out = 100; return true; }
    const std::string_view word(text);
    if      (word == "50")  out = 50;
    else if (word == "75")  out = 75;
    else if (word == "100") out = 100;
    else if (word == "125") out = 125;
    else if (word == "150") out = 150;
    else if (word == "200") out = 200;
    else return false;
    return true;
}

// Each host chooses its startup height. Explicit dimensions always win.
template<int Height>
struct WindowMode {
    static constexpr int default_width(bool wide) { return wide ? Height * 16 / 9 : Height * 4 / 3; }
    int width = default_width(false), height = Height;
    bool fullscreen = false;
};
template<int Height>
inline const char *initial(const char *width, const char *height, const char *fullscreen,
                           bool widescreen, bool cli_fullscreen, WindowMode<Height> &out) {
    out = {WindowMode<Height>::default_width(widescreen), Height, cli_fullscreen};
    if ((width != nullptr) != (height != nullptr)) return "PS2_WINDOW_WIDTH and PS2_WINDOW_HEIGHT must be set together";
    if (width && (!decimal(width, kMaxClientDimension, out.width) || !decimal(height, kMaxClientDimension, out.height)))
        return "PS2_WINDOW_WIDTH/HEIGHT must be decimal integers in 1..2147483647";
    if (fullscreen) {
        const std::string_view word(fullscreen);
        if (word != "0" && word != "1") return "PS2_FULLSCREEN must be 0 or 1";
        out.fullscreen = cli_fullscreen || word == "1";
    }
    return nullptr;
}
struct Rect { int x, y, width, height; };
// Integer pixel fit, centered, no crop. At most one pixel of rounding asymmetry.
constexpr Rect fit(int width, int height, int aspect_width, int aspect_height) {
    if (width <= 0 || height <= 0 || aspect_width <= 0 || aspect_height <= 0) return {0, 0, 0, 0};
    const std::int64_t n = aspect_width, d = aspect_height;
    int w = width, h = height;
    if (static_cast<std::int64_t>(width) * d > static_cast<std::int64_t>(height) * n)
        w = static_cast<int>(static_cast<std::int64_t>(height) * n / d);
    else
        h = static_cast<int>(static_cast<std::int64_t>(width) * d / n);
    // Sub-pixel-aspect windows still get one pixel, not an invalid zero viewport.
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    return {(width - w) / 2, (height - h) / 2, w, h};
}
constexpr Rect fit(int width, int height, bool widescreen) {
    return fit(width, height, widescreen ? 16 : 4, widescreen ? 9 : 3);
}
// Convert the actual pixel viewport, rather than fitting the SDL client again
// and possibly disagreeing at odd DPI-adjusted edges.
constexpr Rect client_viewport(Rect pixels, int pixel_w, int pixel_h, int client_w, int client_h) {
    if (pixel_w <= 0 || pixel_h <= 0 || client_w <= 0 || client_h <= 0) return {};
    const auto edge = [](int x, int client, int drawable) {
        return int((std::int64_t(x) * client + drawable - 1) / drawable);
    };
    const auto x = edge(pixels.x, client_w, pixel_w), y = edge(pixels.y, client_h, pixel_h);
    return {x, y, edge(pixels.x + pixels.width, client_w, pixel_w) - x,
                  edge(pixels.y + pixels.height, client_h, pixel_h) - y};
}
// Actual PC scene texture dimensions; independent of guest buffers and sample grids.
struct SceneExtent { std::uint32_t width, height; };
constexpr SceneExtent scene_extent(int fitted_width, int fitted_height, int percent) {
    if (fitted_width <= 0 || fitted_height <= 0 || percent < 50 || percent > 200) return {};
    const auto target = [percent](int size) {
        return static_cast<std::uint32_t>((static_cast<std::uint64_t>(size) * percent + 99) / 100);
    };
    return {target(fitted_width), target(fitted_height)};
}

// Internal flag in the existing blit uniform, not a host look setting.
inline std::uint32_t presentation_options(std::uint32_t look, bool output_driven) {
    return (look & ~kOutputDriven) | (output_driven ? kOutputDriven : 0u);
}
} // namespace ps2::native_video
