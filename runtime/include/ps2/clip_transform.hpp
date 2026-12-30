#pragma once
#include "ps2/visual_time.hpp"
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ps2::scene_source {

// Column-major f32 products for raster positions and conservative bounds.
// Evaluate the four rows together. Keep the shader's evaluation order even
// on targets with FMA: rounding a shared edge differently changes coverage.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fp-contract=off")
#endif
class ClipTransform {
public:
    using Column = float __attribute__((vector_size(16)));
    struct Batch { Column x,y,z,w; };

private:
    using Bits = std::uint32_t __attribute__((vector_size(16)));
    Column columns_[4];

    enum class Product { point, homogeneous, accumulated, magnitude };
    template<Product mode>
    Vector apply(const Vector &v) const noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        const auto column = [&](unsigned i) {
            if constexpr (mode == Product::magnitude)
                return std::bit_cast<Column>(std::bit_cast<Bits>(columns_[i]) & 0x7fffffffu);
            else return columns_[i];
        };
        const auto factor = [&](unsigned i) {
            if constexpr (mode == Product::magnitude) return std::abs(v[i]);
            else return v[i];
        };
        auto sum = column(0) * factor(0);
        // Accumulating into a zero-filled bound preserves its +0 seed.
        if constexpr (mode == Product::accumulated || mode == Product::magnitude)
            sum = Column{} + sum;
        sum = sum + column(1) * factor(1);
        sum = sum + column(2) * factor(2);
        if constexpr (mode == Product::point) sum = sum + column(3);
        else sum = sum + column(3) * factor(3);
        return std::bit_cast<Vector>(sum);
    }

public:
    explicit ClipTransform(const Matrix &m) noexcept {
        static_assert(sizeof(columns_) == sizeof(m));
        std::memcpy(columns_, &m, sizeof(m));
    }
    explicit ClipTransform(const float (&m)[4][4]) noexcept {
        std::memcpy(columns_, m, sizeof(m));
    }

    // Evaluate four independent affine points. Consecutive lanes belong
    // to consecutive strip vertices, never to a horizontal reduction.
    Batch points(Column x, Column y, Column z) const noexcept {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
        const auto row = [&](unsigned i) {
            return columns_[0][i]*x + columns_[1][i]*y + columns_[2][i]*z + columns_[3][i];
        };
        return {row(0),row(1),row(2),row(3)};
    }

    Vector point(float x, float y, float z) const noexcept {
        return apply<Product::point>({x,y,z,1.f});
    }
    Vector multiply_first(const Vector &v) const noexcept { return apply<Product::homogeneous>(v); }
    Vector multiply(const Vector &v) const noexcept { return apply<Product::accumulated>(v); }
    Vector magnitude(const Vector &v) const noexcept { return apply<Product::magnitude>(v); }
};

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

} // namespace ps2::scene_source
