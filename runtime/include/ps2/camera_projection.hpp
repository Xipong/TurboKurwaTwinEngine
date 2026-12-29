#pragma once

// A 4:3 image need not have square storage pixels. Expand horizontally
// about its center to preserve the original vertical field of view.
#include <cstdint>

namespace ps2::camera_projection {
struct AspectRatio {
    int width, height;
    constexpr bool operator==(const AspectRatio &other) const noexcept {
        return std::int64_t(width) * other.height == std::int64_t(other.width) * height;
    }
};
inline constexpr AspectRatio classic_aspect{4, 3}, wide_aspect{16, 9};
inline constexpr float classic_x_scale = 1.0f, wide_x_scale = 0.75f;

constexpr AspectRatio drawable_aspect(int width, int height, bool follow_drawable) noexcept {
    if (!follow_drawable) return classic_aspect;
    if (width <= 0 || height <= 0) return wide_aspect; // no drawable yet
    // A narrow window fits the original aperture instead of cropping it.
    return std::int64_t(width) * classic_aspect.height >= std::int64_t(height) * classic_aspect.width
        ? AspectRatio{width, height} : classic_aspect;
}
constexpr float x_scale(AspectRatio ratio) noexcept {
    return static_cast<float>((double(classic_aspect.width) * ratio.height) /
                              (double(classic_aspect.height) * ratio.width));
}
constexpr double project_x(double x, double logical_w, double scale) noexcept {
    const auto center = logical_w * 0.5;
    return (x - center) * scale + center;
}
// Vertex uploads round once to binary32. Identity projection must
// preserve the source bits even near zero.
constexpr float project_vertex_x(float x,double logical_w,float scale) noexcept {
    return scale==classic_x_scale ? x : static_cast<float>(project_x(x,logical_w,scale));
}
constexpr double unproject_x(double x, double logical_w, double scale) noexcept {
    const auto center = logical_w * 0.5;
    return (x - center) / scale + center;
}
} // namespace ps2::camera_projection
