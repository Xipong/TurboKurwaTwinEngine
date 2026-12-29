#pragma once
#include "ps2/vu_ops.hpp"
#if defined(__SSE4_1__)
#include <smmintrin.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif
namespace ps2::vuops {
using v4u = u32x4;
using v4i = s32x4;
using v4f = f32x4;

PS2_VU_INLINE void vstore(Reg128 &r, v4u v) { std::memcpy(&r, &v, 16); }
PS2_VU_INLINE v4u vload_ptr(const void *p) {
    v4u v;
    std::memcpy(&v, p, 16);
    return v;
}
PS2_VU_INLINE v4u vsplat(std::uint32_t x) { return vu::v4::splat(x); }
// What the vector units do to every number they take in or give out: an exponent of 255 is an ordinary number that is cut
// down to the largest float (0x7F7FFFFF), and a denormal becomes a zero with its sign.
PS2_VU_INLINE v4u vfix_generic(v4u x) {
    const v4i clamped = __builtin_elementwise_min((v4i)(x & 0x7FFFFFFFu), (v4i){0x7F7FFFFF, 0x7F7FFFFF, 0x7F7FFFFF, 0x7F7FFFFF});
    const v4i normal = (v4f)clamped >= (v4f)(v4i){0x00800000, 0x00800000, 0x00800000, 0x00800000};
    return (x & 0x80000000u) | (v4u)(clamped & normal);
}
#if defined(__SSE4_1__)
// The same on every one of the 2^32 inputs (checked one by one against vfix_generic), as integer operations only. The magnitude is
// cut at the largest float with an unsigned minimum (an exponent of 255, NaNs included, ends up at 0x7F7FFFFF), everything below the
// smallest normal number is zeroed, and the sign is put back. Compared with the float version below (MINPS and CMPPS on the
// magnitude) it has the same six instructions, but the chain from input to output is five cycles long instead of eleven: the
// vector programs are one long chain of such steps (every add and multiply ends in one), which is where their time goes.
PS2_VU_INLINE v4u vfix(v4u x) {
    const __m128i xi = (__m128i)x;
    const __m128i magnitude = _mm_and_si128(xi, _mm_set1_epi32(0x7FFFFFFF));
    const __m128i clamped = _mm_min_epu32(magnitude, _mm_set1_epi32(0x7F7FFFFF));
    const __m128i normal = _mm_cmpgt_epi32(clamped, _mm_set1_epi32(0x007FFFFF));
    return (v4u)_mm_or_si128(_mm_and_si128(xi, _mm_set1_epi32(static_cast<int>(0x80000000u))), _mm_and_si128(clamped, normal));
}
#elif defined(__SSE2__)
// The same on every one of the 2^32 inputs (checked one by one against vfix_generic), in fewer instructions: the SSE2 integer
// minimum only exists for 16-bit lanes and takes four instructions for 32 bits, but MINPS on the magnitude read as a float does the
// cut for all the cases. It hands back its second operand when the first is a NaN (an exponent of 255 with a mantissa) and the
// largest float is the answer in that case too, and +infinity is above it. A denormal is smaller than the smallest normal number,
// which the compare finds (the MXCSR denormal flags are at their default, so the compare sees the true value).
PS2_VU_INLINE v4u vfix(v4u x) {
    const __m128i xi = (__m128i)x;
    const __m128 magnitude = _mm_castsi128_ps(_mm_and_si128(xi, _mm_set1_epi32(0x7FFFFFFF)));
    const __m128 clamped = _mm_min_ps(magnitude, _mm_castsi128_ps(_mm_set1_epi32(0x7F7FFFFF)));
    const __m128 normal = _mm_cmpge_ps(clamped, _mm_castsi128_ps(_mm_set1_epi32(0x00800000)));
    return (v4u)_mm_or_si128(_mm_and_si128(xi, _mm_set1_epi32(static_cast<int>(0x80000000u))), _mm_castps_si128(_mm_and_ps(clamped, normal)));
}
#else
PS2_VU_INLINE v4u vfix(v4u x) { return vfix_generic(x); }
#endif
PS2_VU_INLINE v4u vout(v4f f) { return vfix((v4u)f); }
PS2_VU_INLINE v4f vnorm(v4f f) { return (v4f)vfix((v4u)f); }
// The n variants take operands that already went through vfix.
PS2_VU_INLINE v4u vaddn(v4u a, v4u b) { return vout((v4f)a + (v4f)b); }
PS2_VU_INLINE v4u vsubn(v4u a, v4u b) { return vout((v4f)a - (v4f)b); }
PS2_VU_INLINE v4u vmuln(v4u a, v4u b) { return vout((v4f)a * (v4f)b); }
PS2_VU_INLINE v4u vmaddn(v4u acc, v4u a, v4u b) { return vout((v4f)acc + vnorm((v4f)a * (v4f)b)); }
PS2_VU_INLINE v4u vmsubn(v4u acc, v4u a, v4u b) { return vout((v4f)acc - vnorm((v4f)a * (v4f)b)); }
PS2_VU_INLINE v4u vadd(v4u a, v4u b) { return vaddn(vfix(a), vfix(b)); }
PS2_VU_INLINE v4u vsub(v4u a, v4u b) { return vsubn(vfix(a), vfix(b)); }
PS2_VU_INLINE v4u vmul(v4u a, v4u b) { return vmuln(vfix(a), vfix(b)); }
PS2_VU_INLINE v4u vmadd(v4u acc, v4u a, v4u b) { return vmaddn(vfix(acc), vfix(a), vfix(b)); }
PS2_VU_INLINE v4u vmsub(v4u acc, v4u a, v4u b) { return vmsubn(vfix(acc), vfix(a), vfix(b)); }
PS2_VU_INLINE v4u vftoi_generic(v4u x, int fraction) {
    const v4f f = (v4f)vfix(x) * static_cast<float>(1u << fraction);
    const v4i big = f >= 2147483648.0f;
    const v4i small = f < -2147483648.0f;
    const v4i out = big | small;
    const v4i t = __builtin_convertvector((v4f)((v4i)f & ~out), v4i);
    return (v4u)((t & ~out) | (big & 0x7FFFFFFF) | (small & (v4i)vsplat(0x80000000u)));
}
#if defined(__SSE2__)
// CVTTPS2DQ truncates, and answers 0x80000000 for everything that does not fit, which is the right answer below -2^31 (and for
// -2^31 itself); a number from 2^31 up wants 0x7FFFFFFF, which is that answer turned over bit by bit. Checked against vftoi_generic
// on every one of the 2^32 inputs for each of the four fractions.
PS2_VU_INLINE v4u vftoi(v4u x, int fraction) {
    const __m128 f = _mm_mul_ps((__m128)vfix(x), _mm_set1_ps(static_cast<float>(1u << fraction)));
    const __m128i t = _mm_cvttps_epi32(f);
    const __m128 big = _mm_cmpge_ps(f, _mm_set1_ps(2147483648.0f));
    return (v4u)_mm_xor_si128(t, _mm_castps_si128(big));
}
#else
PS2_VU_INLINE v4u vftoi(v4u x, int fraction) { return vftoi_generic(x, fraction); }
#endif
PS2_VU_INLINE v4u vitof(v4u x, int fraction) {
    const v4i v = (v4i)x;
    v4f f = __builtin_convertvector(v, v4f);
    if (__builtin_reduce_or((v4i)(x + 0x01000000u > 0x02000000u))) {
        const v4i big = f >= 2147483648.0f;
        const v4i back = __builtin_convertvector((v4f)((v4i)f & ~big), v4i);
        const v4i over = big | ((v >= 0) & (back > v)) | ((v < 0) & (back < v));
        f = (v4f)((v4i)f + over);
    }
    return (v4u)(f * (1.0f / static_cast<float>(1u << fraction)));
}

// Lighting evaluates a rounded host float and bounds each intermediate.
// Clip coordinates that require VU truncation use vu_matrix.hpp instead.
PS2_VU_INLINE v4u sum3(v4u p) {
    p = vfix(p);
    return vaddn(vaddn(vsplat(p[0]), vsplat(p[1])), vsplat(p[2]));
}
PS2_VU_INLINE v4u power(v4u value, unsigned squares) {
    value = vfix(value);
    while (squares--) value = vmuln(value, value);
    return value;
}
PS2_VU_INLINE v4u clamp_color(v4u color, v4u limit) {
    return vftoi(vu::v4::min(vu::v4::max(color, vsplat(0)), limit), 0);
}

// A draw reuses the same directions and colors at every vertex. Normalize
// the coefficients once. Every multiply and add still bounds its own result.
struct LightBasis {
    v4u x, y, z;
    LightBasis(v4u a, v4u b, v4u c) : x(vfix(a)), y(vfix(b)), z(vfix(c)) {}

    PS2_VU_INLINE v4u xy(v4u v) const {
        v = vfix(v);
        return vmaddn(vmuln(x, vsplat(v[0])), y, vsplat(v[1]));
    }
    PS2_VU_INLINE v4u transform(v4u v) const {
        return vmaddn(xy(v), z, vsplat(vfix(v)[2]));
    }
};
struct LightPalette {
    v4u channels[4];
    LightPalette(v4u a, v4u b, v4u c, v4u d) : channels{vfix(a), vfix(b), vfix(c), vfix(d)} {}

    PS2_VU_INLINE v4u accumulate(v4u color, v4u intensity) const {
        intensity = vfix(intensity);
        color = vfix(color);
        for (unsigned j = 0; j < 4; ++j)
            color = vmaddn(color, channels[j], vsplat(intensity[j]));
        return color;
    }
};
} // namespace ps2::vuops
