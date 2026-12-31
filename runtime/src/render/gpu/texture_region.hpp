#pragma once
#include <cstdint>
#include <numeric>
#include <optional>

namespace ps2::renderer::gpu::hw::native_image {

struct TextureRect {
    std::uint32_t x{},y{},width{},height{};
    bool operator==(const TextureRect &) const = default;

    // Empty rectangles are not sampleable. Widen before adding untrusted extents.
    constexpr bool contains(TextureRect other) const noexcept {
        return other.width && other.height && other.x>=x && other.y>=y &&
            std::uint64_t(other.x)+other.width<=std::uint64_t(x)+width &&
            std::uint64_t(other.y)+other.height<=std::uint64_t(y)+height;
    }
};

struct TextureCrop {
    TextureRect source; // absolute coordinates in the original image
    TextureRect pixels; // relative to the replacement covering the source chart
};

// Find the smallest enclosing crop whose edges coincide in both grids. A
// fractional scale must not shift the UV origin or stretch a rounded crop.
inline constexpr std::optional<TextureCrop> exact_crop(TextureRect chart,TextureRect requested,
        std::uint32_t width,std::uint32_t height) noexcept {
    if (!width || !height || !chart.contains(requested)) return {};
    struct Axis { std::uint32_t source,extent,pixel,count; };
    const auto axis=[](std::uint32_t first,std::uint32_t count,std::uint32_t origin,
                       std::uint32_t extent,std::uint32_t pixels) {
        const auto step=extent/std::gcd(extent,pixels);
        const auto lo=(first-origin)/step*step;
        const auto hi=((first-origin+count-1)/step+1)*step;
        const auto pixel=std::uint32_t(std::uint64_t(lo)*pixels/extent);
        const auto end=std::uint32_t(std::uint64_t(hi)*pixels/extent);
        return Axis{origin+lo,hi-lo,pixel,end-pixel};
    };
    const auto x=axis(requested.x,requested.width,chart.x,chart.width,width);
    const auto y=axis(requested.y,requested.height,chart.y,chart.height,height);
    return TextureCrop{{x.source,y.source,x.extent,y.extent},{x.pixel,y.pixel,x.count,y.count}};
}

} // namespace ps2::renderer::gpu::hw::native_image
