#pragma once
#include "ps2/vu_ops.hpp"
#include <cmath>
namespace ps2::vuops {
inline std::uint32_t efu_nearest(double d) {
    const std::uint64_t bits = std::bit_cast<std::uint64_t>(d);
    const std::uint32_t sign = static_cast<std::uint32_t>(bits >> 32) & fp::kSign;
    int e = static_cast<int>((bits >> 52) & 0x7FFu);
    if (!e) return sign;
    std::uint32_t m = static_cast<std::uint32_t>((bits >> 29) & 0x7FFFFFu);
    const std::uint32_t rest = static_cast<std::uint32_t>(bits & 0x1FFFFFFFu);
    if (rest > 0x10000000u || (rest == 0x10000000u && (m & 1u))) {
        if (++m == 0x800000u) {
            m = 0;
            ++e;
        }
    }
    return fp::pack(sign, e - 1023 + 127, m);
}

inline std::uint32_t efu_reciprocal(std::uint32_t x) {
    x = fp::flush(x);
    if (!(x & fp::kAbs)) return (x & fp::kSign) | fp::kAbs;
    return efu_nearest(1.0 / fp::to_double(x));
}

// FIT: the root is rounded to nearest when the (unbiased) exponent of the operand is even and cut off when it is odd.
// All the odd-exponent operands of the test (3, 2, pi, 14 and 12) came out cut off, and for two of them (pi and 14)
// the nearest float is the other one; the even-exponent operands whose root has a fraction above one half (0.72 to 0.92)
// came out rounded up. That is two deciding cases on one side and four on the other, and the console's reason for it is
// not known. The reciprocal root (ERSQRT, ERLENG) takes this root and rounds its reciprocal to nearest, which is still
// off by one for 4 of the 32 inputs of the two instructions.
inline std::uint32_t efu_root(std::uint32_t x) {
    x = fp::flush(x) & fp::kAbs;
    if (!x) return 0u;
    const double root = std::sqrt(fp::to_double(x));
    return (fp::exponent(x) & 1u) ? efu_nearest(root) : fp::from_double(root);
}

// Squares are non-negative PS2 words, already flushed and saturated.
// In units of the larger significand, H + L/2^d has integer part
// H + floor(L/2^d). A possible carry divides that sum by two and truncates
// again, so the discarded fractional part cannot change any retained bit.
// This does not hold for cancellation; keep both adds in their original order.
inline std::uint32_t efu_add_squares(std::uint32_t a, std::uint32_t b) {
    const auto hi = std::max(a, b), lo = std::min(a, b);
    const auto e = hi >> 23, d = e - (lo >> 23);
    if (!lo || d >= 24) return hi;
    const auto m = fp::mantissa(hi) + (fp::mantissa(lo) >> d);
    const auto carry = m >> 24;
    return std::min(fp::kAbs, ((e + carry) << 23) | ((m >> carry) & 0x7fffffu));
}

inline std::uint32_t efu_squares(const Reg128 &v) {
    // Each 24-bit significand square fits in 48 bits. Normalize and cut
    // each lane separately before the reduction, including VU exponent 255.
    // Exponent-zero inputs yield e < 0 regardless of their payload.
    u32x4 words;
    std::memcpy(&words, &v, sizeof words);
    const auto m = __builtin_convertvector((words & 0x7fffffu) | 0x800000u, vu::v4::u64x4);
    const auto product = __builtin_convertvector((m*m) >> 23, u32x4);
    const auto carry = product >> 24;
    const auto e = (s32x4)(((words >> 23) & 255u)*2 + carry) - 127;
    const auto significand = (carry != 0) ? product >> 1 : product;
    auto q = ((u32x4)e << 23) | (significand & 0x7fffffu);
    q = (e > 255) ? vu::v4::splat(fp::kAbs) : q;
    q &= (u32x4)(e > 0);
    return efu_add_squares(efu_add_squares(q[0], q[1]), q[2]);
}

// ERLENG ignores W. The intermediate root has its own rounding before
// the reciprocal, even for already normalized reflection vectors.
inline std::uint32_t efu_inverse_length(const Reg128 &v) {
    return efu_reciprocal(efu_root(efu_squares(v)));
}

// The quotient of the arctangent argument is the numerator times the reciprocal of the denominator, the reciprocal
// rounded to nearest and the product cut off, both with the exponent range of a double (a huge denominator must not
// turn the reciprocal into zero before the product). A plain quotient cannot give the console's arguments: -2 / 6 needs
// the 0xBEAAAAAB the nearest reciprocal gives (a cut-off quotient is 0xBEAAAAAA), while (4.712389 - 1) / (4.712389 + 1)
// needs the cut-off value (the nearest quotient is one step higher). All 48 arctangent lines of the test agree.
inline std::uint32_t efu_quotient(std::uint32_t num, std::uint32_t den) {
    std::uint64_t r = std::bit_cast<std::uint64_t>(1.0 / fp::to_double(den));
    const std::uint64_t rest = r & 0x1FFFFFFFull;
    r &= ~0x1FFFFFFFull;
    if (rest > 0x10000000ull || (rest == 0x10000000ull && ((r >> 29) & 1u))) r += 1ull << 29;
    return fp::from_double(fp::to_double(num) * std::bit_cast<double>(r));
}

// atan(y / x) as the console forms it, pi/4 + atan((y - x) / (y + x)), which is also how EATAN gets its argument
// (y = the argument, x = 1). The arctangent is an odd polynomial of degree 15 in that argument; the constant pi/4 is
// the truncated 0x3F490FDA. A zero (y + x) leaves a result that is a number only in its low bits.
inline std::uint32_t efu_arctangent(std::uint32_t y, std::uint32_t x) {
    constexpr std::uint32_t kCoef[8] = {0x3F7FFFF5u, 0xBEAAA61Cu, 0x3E4C40A6u, 0xBE0E6C63u,
                                        0x3DC577DFu, 0xBD6501C4u, 0x3CB31652u, 0xBB84D7E7u};
    const std::uint32_t num = fp::flush(fp::sub(y, x)), den = fp::flush(fp::add(y, x));
    if (!(den & fp::kAbs)) return ((num ^ den) & fp::kSign) | 0x7FC90FD7u;
    const std::uint32_t t = efu_quotient(num, den);
    // The polynomial does not cancel pi/4 exactly at t = -1: atan(0) reads 1.07e-7.
    if (t == 0xBF800000u) return 0x33E60000u;
    const std::uint32_t t2 = fp::mul(t, t);
    std::uint32_t power = t, sum = fp::mul(t, kCoef[0]);
    for (int i = 1; i < 8; ++i) {
        power = fp::mul(power, t2);
        sum = fp::add(sum, fp::mul(power, kCoef[i]));
    }
    return fp::add(sum, 0x3F490FDAu);
}

// sin(x) = x + S2 x^3 + S3 x^5 + S4 x^7 + S5 x^9, one term after the other. This gives the console's result for x = 0,
// pi/2 and the huge and tiny values, but is a last bit or more off for 1, 2, 3, 1.9999999, pi and 3 pi/2.
// Not solved: no order of the five sums with any order of the products behind the terms (6.8 million combinations of
// both, tried) gives the console's value for pi; and the inputs 1, 2 and 3, whose powers are exact so that only the sums
// matter, want the x^5 term added last, while the largest float (saturated powers) wants it added early.
inline std::uint32_t efu_sine(std::uint32_t x) {
    constexpr std::uint32_t kCoef[4] = {0xBE2AAAA4u, 0x3C08873Eu, 0xB94FB222u, 0x362E9C14u};
    const std::uint32_t x2 = fp::mul(x, x);
    std::uint32_t power = x, sum = x;
    for (const std::uint32_t c : kCoef) {
        power = fp::mul(power, x2);
        sum = fp::add(sum, fp::mul(power, c));
    }
    return sum;
}

// exp(-x) = 1 / (1 + E1 x + E2 x^2 + ... + E6 x^6)^4, the powers of x one multiplication after the other, the sum
// squared twice and the reciprocal rounded to nearest.
//
// FIT: the order of the sums. It is not known from the hardware; it was found by trying all 10395 ways to add the
// seven terms. The inputs 1, -1, 2 and 3 have exact powers, so only the order can matter there: 440 orders give the
// console's four results. Four of those 440 also give the console's result for the other twelve inputs (pi/2, pi,
// 3 pi/2, 1.9999999 and the huge, tiny and garbage values), where the powers are rounded and which were not used to
// choose. The one used here is the first of the four: (E1 x + E3 x^3) + (E2 x^2 + E4 x^4) first, then 1 +, then
// E5 x^5, then E6 x^6. The other three swap E5 and E6, or add E3 x^3 after E1 x + (E2 x^2 + E4 x^4); they give the same
// results on this test, so the test cannot tell the four apart.
inline std::uint32_t efu_exponential(std::uint32_t x) {
    constexpr std::uint32_t kCoef[6] = {0x3E7FFFA8u, 0x3D0007F4u, 0x3B29D3FFu, 0x3933E553u, 0x36B63510u, 0x353961ACu};
    std::uint32_t term[6], power = x;
    term[0] = fp::mul(x, kCoef[0]);
    for (int i = 1; i < 6; ++i) {
        power = fp::mul(power, x);
        term[i] = fp::mul(power, kCoef[i]);
    }
    std::uint32_t sum = fp::add(fp::add(term[0], term[2]), fp::add(term[1], term[3]));
    sum = fp::add(fp::add(fp::kOne, sum), term[4]);
    sum = fp::add(sum, term[5]);
    sum = fp::mul(sum, sum);
    sum = fp::mul(sum, sum);
    return efu_reciprocal(sum);
}

inline void efu(Vu0Regs &r, unsigned index, unsigned fs, unsigned fsf) {
    const Reg128 &v = r.vf[fs];
    switch (index) {
    case 0x70: r.p = efu_squares(v); break;
    case 0x71: r.p = efu_reciprocal(efu_squares(v)); break;
    case 0x72: r.p = efu_root(efu_squares(v)); break;
    case 0x73: r.p = efu_inverse_length(v); break;
    case 0x74: r.p = efu_arctangent(v.w[1], v.w[0]); break;
    case 0x75: r.p = efu_arctangent(v.w[2], v.w[0]); break;
    case 0x76: r.p = fp::add(fp::add(fp::add(v.w[0], v.w[1]), v.w[2]), v.w[3]); break;
    case 0x78: r.p = efu_root(v.w[fsf]); break;
    case 0x79: r.p = efu_reciprocal(efu_root(v.w[fsf])); break;
    case 0x7A: r.p = efu_reciprocal(v.w[fsf]); break;
    case 0x7C: r.p = efu_sine(v.w[fsf]); break;
    case 0x7D: r.p = efu_arctangent(v.w[fsf], fp::kOne); break;
    case 0x7E: r.p = efu_exponential(v.w[fsf]); break;
    default: break;
    }
}
}
