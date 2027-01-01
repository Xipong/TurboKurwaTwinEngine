#pragma once

#include <cstdint>

namespace ps2::ipu {

bool has_avx2() noexcept;

// The 8 x 8 inverse transform of BDEC: 64 dequantised coefficients in (row v, column u), 64 pixels out (row y, column x), each the
// double-precision sum of cos(y, v) * cos(x, u) * coefficient rounded half up and clamped to -256..255.
// `idct` is the fast version (AVX2 selected at runtime on supported x86 CPUs), `idct_plain` the plain C++ one; both give the same pixels bit for bit for
// the decoder coefficient domain (tests/idct_exact.cpp checks that against the old code).
void idct(const int *in, std::int16_t *out);
void idct_plain(const int *in, std::int16_t *out);

// A support certificate built while decoding nonzero coefficients. OR of
// the final coefficient positions records whether either tensor axis varies.
// A conservative superset of positions is valid; missing a nonzero is not.
struct IdctSupport {
    unsigned positions{};
    constexpr void include(unsigned position, int coefficient) noexcept {
        if (coefficient) positions |= position;
    }
    constexpr bool general() const noexcept { return (positions & 7u) && (positions & 56u); }
    constexpr bool horizontal() const noexcept { return !(positions & 56u); }
};

// Internal DC-axis entry points; use the support-aware overloads below.
void idct_dc_axis(const int *in, std::int16_t *out, bool horizontal);
void idct_dc_axis_plain(const int *in, std::int16_t *out, bool horizontal);

inline void idct(const int *in, std::int16_t *out, IdctSupport support) {
    if (support.general()) return idct(in, out);
    idct_dc_axis(in, out, support.horizontal());
}
inline void idct_plain(const int *in, std::int16_t *out, IdctSupport support) {
    if (support.general()) return idct_plain(in, out);
    idct_dc_axis_plain(in, out, support.horizontal());
}

// Writes a uniform DC-only intra block when MPEG mismatch control and rounding permit it.
bool idct_intra_dc(int dc, std::int16_t *out);

}  // namespace ps2::ipu

