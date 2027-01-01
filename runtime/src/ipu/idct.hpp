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

// OR of the nonzero positions except (7,7), which mismatch control can
// toggle after decoding. The dispatcher reads the actual final corner.
// A conservative superset of the other positions is safe.
struct IdctSupport {
    unsigned positions{};
    constexpr void include(unsigned position, int coefficient) noexcept {
        if (position != 63 && coefficient) positions |= position;
    }
    constexpr bool general() const noexcept { return (positions & 7u) && (positions & 56u); }
    constexpr bool horizontal() const noexcept { return !(positions & 56u); }
    // Both frequency coordinates are in {0,1}.
    constexpr bool low_pair() const noexcept { return (positions & ~9u) == 0; }
};

void idct_dc_axis(const int *in, std::int16_t *out, bool horizontal);
void idct_dc_axis_plain(const int *in, std::int16_t *out, bool horizontal);
void idct_low_pair(const int *in, std::int16_t *out);
void idct_low_pair_plain(const int *in, std::int16_t *out);

inline void idct(const int *in, std::int16_t *out, IdctSupport support) {
    if (!support.general() && !in[63]) return idct_dc_axis(in, out, support.horizontal());
    if (support.low_pair()) return idct_low_pair(in, out);
    idct(in, out);
}
inline void idct_plain(const int *in, std::int16_t *out, IdctSupport support) {
    if (!support.general() && !in[63]) return idct_dc_axis_plain(in, out, support.horizontal());
    if (support.low_pair()) return idct_low_pair_plain(in, out);
    idct_plain(in, out);
}

// Writes a uniform DC-only intra block when MPEG mismatch control and rounding permit it.
bool idct_intra_dc(int dc, std::int16_t *out);

}  // namespace ps2::ipu

