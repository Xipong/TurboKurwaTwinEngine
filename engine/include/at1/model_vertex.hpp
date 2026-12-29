#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace ps2::mesh {

// The command stream and the resident vertex buffer share object-space XYZ,
// unscaled UV and byte colors. All material state travels separately.
struct ModelVertex {
    float x,y,z,u,v;
    std::uint8_t r,g,b,a;
};
static_assert(sizeof(ModelVertex)==24 && offsetof(ModelVertex,u)==12 && offsetof(ModelVertex,r)==20);
static_assert(std::is_trivially_copyable_v<ModelVertex>);

} // namespace ps2::mesh
