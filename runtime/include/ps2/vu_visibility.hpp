#pragma once
#include "ps2/vu_matrix.hpp"
#include "ps2/scene_aperture.hpp"

namespace ps2::vu_math {
namespace detail {
// Is the *VU subtraction* positive? A raw comparison alone is wrong near
// zero: two distinct normal inputs can have a difference that flushes.
// A set high exponent bit certifies that at least one biased exponent is
// >=32. For magnitude subtraction the smallest possible nonzero gap to a
// smaller word is one ULP in the binade immediately below the larger value:
// 2^(32-127-24) or greater, safely normal. The VU guard-bit truncation of
// the smaller significand can only increase that gap. Opposite signs add
// magnitudes. Thus the raw signed-magnitude order suffices in this region,
// including exponent 255 (not a host NaN) and a tiny other operand.
inline bool positive_difference(std::uint32_t a,std::uint32_t b) noexcept {
    if((a|b)&0x70000000u) return fp::order_key(a)>fp::order_key(b);
    return static_cast<std::int32_t>(fp::sub(a,b))>0;
}
} // namespace detail

// Strict test after the VU perspective divide. Keep the unquantized XY
// lanes for the plane tests and the original W for the near threshold.
inline bool inside_projected(const Projected &p,const camera_projection::SceneAperture &frame,
                             std::uint32_t minimum_w) noexcept {
    const auto left=frame.source_origin_x16/16.f,top=frame.source_origin_y16/16.f;
    const auto bits=[](float v){return std::bit_cast<std::uint32_t>(v);};
    return detail::positive_difference(p.divided[0],bits(left)) &&
           detail::positive_difference(p.divided[1],bits(top)) &&
           detail::positive_difference(bits(left+frame.logical_width),p.divided[0]) &&
           detail::positive_difference(bits(top+frame.logical_height),p.divided[1]) &&
           fp::key(p.divided[2])>0 && detail::positive_difference(p.clip[3],minimum_w);
}

// Reject when no XYZ corner lies strictly inside the XY/W window and W range.
// A box can cross the entire window and still fail this corner test.
// Input W is always one. The transformed Z and the limits' Z lanes are unused.
inline bool outside_xyw(const FloatVec &low,const FloatVec &high,const FloatMat &matrix,
                        const FloatVec &lower,const FloatVec &upper) noexcept {
    const auto inside=[](std::uint32_t p,std::uint32_t lo,std::uint32_t hi) {
        return detail::positive_difference(p,lo) && detail::positive_difference(hi,p);
    };
    const auto a=from_float(low),b=from_float(high);
    const auto lo=from_float(lower),hi=from_float(upper);
    const auto columns=std::bit_cast<Mat>(matrix);
    unsigned duplicate=0;
    for(unsigned axis=0;axis<3;++axis)
        if(a[axis]==b[axis])duplicate|=1u<<axis;
    for(unsigned i=0;i<8;++i) {
        if(i&duplicate)continue;
        const Vec point{i&1 ? b[0] : a[0],i&2 ? b[1] : a[1],i&4 ? b[2] : a[2],fp::kOne};
        const auto clip=transform(columns,point);
        const auto w=clip[3];
        if(!inside(w,lo[3],hi[3]))continue;
        const auto visible=[&](unsigned lane) {
            return inside(clip[lane],fp::mul(lo[lane],w),fp::mul(hi[lane],w));
        };
        if(visible(0) && visible(1))return false;
    }
    return true;
}

} // namespace ps2::vu_math
