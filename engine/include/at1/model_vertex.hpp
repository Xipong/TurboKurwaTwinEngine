#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace ps2::mesh {

// The command stream and the resident vertex buffer share object-space XYZ,
// unscaled UV and byte colors. All material state travels separately.
struct ModelVertex {
    float x,y,z,u,v;
    std::uint8_t r,g,b,a;

    // Preserve the five VU words verbatim, including signed zeros and
    // non-IEEE bit patterns. RGBA occupies the last little-endian word.
    static constexpr ModelVertex from_words(std::array<std::uint32_t,6> xyz_uv_rgba) noexcept {
        static_assert(std::endian::native == std::endian::little);
        return std::bit_cast<ModelVertex>(xyz_uv_rgba);
    }
};
static_assert(sizeof(ModelVertex)==24 && offsetof(ModelVertex,u)==12 && offsetof(ModelVertex,r)==20);
static_assert(std::is_trivially_copyable_v<ModelVertex>);

} // namespace ps2::mesh
