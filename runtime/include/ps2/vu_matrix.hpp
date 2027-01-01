#pragma once

// Column-major matrices for models and effects. These operations preserve the
// authored arithmetic, but have no emulated register file, flags, accumulator,
// instruction masks or architectural side effects.
#include "ps2/fpu.hpp"
#include "ps2/vu.hpp"
#include <array>
#include <bit>
#include <cstdint>

namespace ps2::vu_math {
using Vec=std::array<std::uint32_t,4>;
using Mat=std::array<Vec,4>;
using FloatVec=std::array<float,4>;
using FloatMat=std::array<FloatVec,4>;
inline Vec from_float(const FloatVec &v) noexcept {
    return std::bit_cast<Vec>(v);
}
inline FloatVec to_float(const Vec &v) noexcept {
    return std::bit_cast<FloatVec>(v);
}
inline Vec from_integer(const Vec &v,int fraction=0) noexcept {
    Vec out;
    for(unsigned i=0;i<4;++i)out[i]=fp::from_fixed(std::bit_cast<std::int32_t>(v[i]),fraction);
    return out;
}
inline Vec add(const Vec &a,const Vec &b) noexcept {
    Vec out;for(unsigned i=0;i<4;++i)out[i]=fp::add(a[i],b[i]);return out;
}
inline Vec sub(const Vec &a,const Vec &b) noexcept {
    Vec out;for(unsigned i=0;i<4;++i)out[i]=fp::sub(a[i],b[i]);return out;
}
inline Vec scale(const Vec &a,std::uint32_t b) noexcept {
    Vec out;for(unsigned i=0;i<4;++i)out[i]=fp::mul(a[i],b);return out;
}
inline std::uint32_t dot3(const Vec &a,const Vec &b) noexcept {
    return fp::add(fp::add(fp::mul(a[0],b[0]),fp::mul(a[1],b[1])),fp::mul(a[2],b[2]));
}
inline std::uint32_t dot(const Vec &a,const Vec &b) noexcept {
    return fp::add(dot3(a,b),fp::mul(a[3],b[3]));
}
template<unsigned Terms=4>
inline Vec transform(const Mat &matrix,const Vec &point) noexcept {
    static_assert(Terms==3 || Terms==4);
    // Reuse the exact four-lane numerical primitives without their register
    // publication or MAC/status work. Ordinary vertices need one value chain;
    // exceptional exponents retain the scalar arithmetic's exact behavior.
    u32x4 bad{};
    auto lanes=vu::v4::mul(std::bit_cast<u32x4>(matrix[0]),vu::v4::splat(point[0]),bad);
    for(unsigned column=1;column<Terms;++column)
        lanes=vu::v4::madd(lanes,std::bit_cast<u32x4>(matrix[column]),vu::v4::splat(point[column]),bad);
    auto out=std::bit_cast<Vec>(lanes);
    // An exponent at the host range limit affects only its own dot product.
    const unsigned mask=vu::v4::tops(bad);
    if(!mask)return out;
    for(unsigned lane=0;lane<4;++lane) {
        if(!(mask & (1u<<lane)))continue;
        const Vec row{matrix[0][lane],matrix[1][lane],matrix[2][lane],matrix[3][lane]};
        if constexpr(Terms==3)out[lane]=dot3(row,point);
        else out[lane]=dot(row,point);
    }
    return out;
}
// Float storage preserves the bit representation. Clip and picking boundaries
// still use the per-operation truncation of the integer-word form.
inline FloatVec transform(const FloatMat &matrix,const FloatVec &point) noexcept {
    return to_float(transform(std::bit_cast<Mat>(matrix),from_float(point)));
}
// Direction vectors omit the translation term entirely. Even adding a
// zero product can change the sign of a component on a clipping boundary.
template<unsigned Terms=4>
inline FloatVec transform_xyz(const FloatMat &matrix,const FloatVec &point) noexcept {
    auto result=transform<Terms>(std::bit_cast<Mat>(matrix),from_float(point));
    result[3]=Terms==4 ? fp::kOne : 0u;
    return to_float(result);
}
inline Vec cross3(const Vec &a,const Vec &b) noexcept {
    Vec out{};
    for(unsigned i=0;i<3;++i)out[i]=fp::sub(fp::mul(a[(i+1)%3],b[(i+2)%3]),
                                         fp::mul(a[(i+2)%3],b[(i+1)%3]));
    return out;
}
// A rigid basis only needs transposition. Scaled axes need cofactors
// and the VU reciprocal, including its defined zero-determinant result.
inline FloatMat inverse_affine(const FloatMat &world,bool scaled) noexcept {
    auto rows=std::bit_cast<Mat>(world);
    auto reciprocal=fp::kOne;
    if(scaled) {
        const auto axes=rows;
        for(unsigned i=0;i<3;++i)rows[i]=cross3(axes[(i+1)%3],axes[(i+2)%3]);
        reciprocal=fp::div(fp::kOne,dot3(axes[2],rows[2])).value;
    }
    Mat inverse{};
    for(unsigned col=0;col<3;++col)for(unsigned lane=0;lane<3;++lane) {
        auto x=rows[lane][col];
        if(col!=lane)x=fp::add(0,x);
        inverse[col][lane]=scaled ? fp::mul(x,reciprocal) : x;
    }
    inverse[3]=transform<3>(inverse,sub({},rows[3]));
    inverse[3][3]=fp::kOne;
    return std::bit_cast<FloatMat>(inverse);
}
namespace detail {
// A column supported on its own axis needs one vector product instead of
// four. Zero products cannot simply disappear in VU arithmetic: if the
// selected product is zero (including underflow), the result is -0 exactly
// when all four products are negative zeros. Keep their sign intersection.
// This restriction is exact even for the console's exponent 255, denormals
// and saturation, and does not reassociate an ordinary column.
template<unsigned Axis>
inline Vec axis_column(const Mat &a,std::uint32_t factor) noexcept {
    const auto selected=std::bit_cast<u32x4>(a[Axis]);
    const auto others=std::bit_cast<u32x4>(a[(Axis+1)%4]) &
        std::bit_cast<u32x4>(a[(Axis+2)%4]) & std::bit_cast<u32x4>(a[(Axis+3)%4]);
    const auto sign=vu::v4::splat(factor&fp::kSign);
    u32x4 product;
    if((factor&fp::kAbs)==fp::kOne)product=vu::v4::flush(selected)^sign;
    else if(!fp::exponent(factor))product=(selected^sign)&fp::kSign;
    else {
        u32x4 bad{};
        product=vu::v4::mul(selected,vu::v4::splat(factor),bad);
        const auto mask=vu::v4::tops(bad);
        if(mask)for(unsigned lane=0;lane<4;++lane)
            if(mask&(1u<<lane))product[lane]=fp::mul(a[Axis][lane],factor);
    }
    const auto zero_sign=others&(selected^sign)&fp::kSign;
    const auto zero=(u32x4)((product&fp::kAbs)==0u);
    return std::bit_cast<Vec>((product&~zero)|(zero_sign&zero));
}
[[gnu::noinline]] inline Mat axis_aligned_product(const Mat &a,const Mat &b) noexcept {
    return {axis_column<0>(a,b[0][0]),axis_column<1>(a,b[1][1]),axis_column<2>(a,b[2][2]),
        (b[3][0]|b[3][1]|b[3][2]) ? transform(a,b[3]) : axis_column<3>(a,b[3][3])};
}
} // namespace detail
inline Mat multiply(const Mat &a,const Mat &b) noexcept {
    // Canonical +0 off-axis entries prove the restriction for the first
    // three columns of an axis-aligned affine or diagonal transform. The
    // translation remains a full transform unless it too has one term.
    // Other matrices, including signed off-axis zeros, keep the old path.
    if(!(b[0][1]|b[0][2]|b[0][3]) && !(b[1][0]|b[1][2]|b[1][3]) && !(b[2][0]|b[2][1]|b[2][3]))
        return detail::axis_aligned_product(a,b);
    Mat out;for(unsigned i=0;i<4;++i)out[i]=transform(a,b[i]);return out;
}
inline FloatMat multiply(const FloatMat &a,const FloatMat &b) noexcept {
    return std::bit_cast<FloatMat>(multiply(std::bit_cast<Mat>(a),std::bit_cast<Mat>(b)));
}
struct Projected {
    Vec clip{},divided{},integer{};
    std::uint32_t reciprocal{};
};
inline Projected project(const Mat &matrix,const Vec &point) noexcept {
    Projected out;
    out.clip=transform(matrix,point);
    out.reciprocal=fp::div(fp::kOne,out.clip[3]).value;
    out.divided=out.clip;
    for(unsigned i=0;i<3;++i)out.divided[i]=fp::mul(out.clip[i],out.reciprocal);
    for(unsigned i=0;i<4;++i)out.integer[i]=fp::to_fixed(out.divided[i],i<2?4:0);
    return out;
}
} // namespace ps2::vu_math
