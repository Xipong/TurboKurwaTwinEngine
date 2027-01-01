#include "idct.hpp"

#include <algorithm>
#include <cmath>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ps2::ipu {

bool has_avx2() noexcept {
#if !defined(__x86_64__) && !defined(__i386__)
    return false;
#elif defined(_WIN32)
    // ClangCL does not link the GNU CPU model used by __builtin_cpu_supports.
    return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) != 0;
#else
    return __builtin_cpu_supports("avx2");
#endif
}

namespace {

struct Cosines {
    alignas(32) double cosines[8][8];    // [x][u]
    alignas(32) double cosines_t[8][8];  // the same values, indexed [u][x]: the transform adds one coefficient to all eight outputs at a time

    Cosines() {
        for (int x = 0; x < 8; ++x)
            for (int u = 0; u < 8; ++u) {
                cosines[x][u] = (u ? 0.5 : 0.5 / std::sqrt(2.0)) * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0);
                cosines_t[u][x] = cosines[x][u];
            }
    }
};

const Cosines &tables() {
    static const Cosines t;
    return t;
}

// A DC-axis coefficient has the *same stored multiplier* at every
// coordinate. For inputs supported on a single DC axis, only eight
// output values are distinct. Evaluate those values with the original
// horizontal-then-vertical product order, then expand by exact copies.
// This is a finite tensor-axis saving, not a reassociated cosine transform.
std::int16_t pixel(double sum) {
    return static_cast<std::int16_t>(std::clamp(static_cast<int>(std::floor(sum + 0.5)), -256, 255));
}

}  // namespace

void idct_dc_axis_plain(const int *in, std::int16_t *out, bool horizontal) {
    const Cosines &t = tables();
    const double dc = t.cosines[0][0];
    double distinct[8] = {};
    if (horizontal) {
        for (int u = 0; u < 8; ++u) if (in[u])
            for (int x = 0; x < 8; ++x) distinct[x] += t.cosines_t[u][x] * in[u];
        for (int x = 0; x < 8; ++x) out[x] = pixel(0.0 + dc * distinct[x]);
        for (int y = 1; y < 8; ++y) std::copy_n(out, 8, out + y * 8);
    } else {
        for (int v = 0; v < 8; ++v) if (in[v * 8]) {
            const double row = 0.0 + dc * in[v * 8];
            for (int y = 0; y < 8; ++y) distinct[y] += t.cosines_t[v][y] * row;
        }
        for (int y = 0; y < 8; ++y) std::fill_n(out + y * 8, 8, pixel(distinct[y]));
    }
}

// The top-left 2x2 of the coefficient plane and the final mismatch
// corner activate at most three horizontal rows. Keep their intermediates
// in coefficient order. DC along the vertical axis is identical for every
// output row, so the first vertical product can also be reused exactly.
// Do not fold the two factors together or use cosine sign symmetries:
// the decoder's binary64 rounding and its stored table are authoritative.
void idct_low_pair_plain(const int *in, std::int16_t *out) {
    const Cosines &t = tables();
    const double dc = t.cosines[0][0];
    double base[8], row1[8], row7[8];
    for (int x = 0; x < 8; ++x) {
        const double c1 = t.cosines_t[1][x];
        const double row0 = dc * in[0] + c1 * in[1];
        base[x] = dc * row0;
        row1[x] = dc * in[8] + c1 * in[9];
        row7[x] = t.cosines_t[7][x] * in[63];
    }
    for (int y = 0; y < 8; ++y) {
        const double c1 = t.cosines_t[1][y], c7 = t.cosines_t[7][y];
        for (int x = 0; x < 8; ++x)
            out[y * 8 + x] = pixel((base[x] + c1 * row1[x]) + c7 * row7[x]);
    }
}

bool idct_intra_dc(int dc, std::int16_t *out) {
    // DC contributes dc/8 everywhere. For even DC, MPEG-2 mismatch control may
    // add the (7,7) coefficient, whose contribution is strictly below 1/4 pixel.
    // Only exact half-pixel DC levels can then round differently across the block.
    if ((dc & 7) == 4) return false;
    const auto pixel = static_cast<std::int16_t>(std::clamp((dc + 4) >> 3, -256, 255));
    std::fill_n(out, 64, pixel);
    return true;
}

void idct_plain(const int *in, std::int16_t *out) {
    // Same sums in the same order as the plain 8 x 8 x 8 version, but the terms whose coefficient is zero are left out: such a term adds
    // +0.0 or -0.0, and a sum that starts at +0.0 is never -0.0 (round to nearest), so the sum and the picture stay bit for bit the
    // same. A video block has few non-zero coefficients, so most of the 1024 multiplications are gone.
    // The eight outputs of a row are summed side by side (one coefficient added to all eight, in the order of the coefficients), which
    // is the same sum for every output as one at a time, only the compiler can now do four or two of them in one instruction.
    const Cosines &t = tables();
    alignas(32) double rows[8][8];
    int live[8], live_rows = 0;
    for (int v = 0; v < 8; ++v) {
        const int *row = in + v * 8;
        int at[8], count = 0;
        for (int u = 0; u < 8; ++u)
            if (row[u]) at[count++] = u;
        if (!count) continue;  // an all-zero row adds nothing in the second pass either
        live[live_rows++] = v;
        double acc[8] = {};
        for (int k = 0; k < count; ++k) {
            const double w = row[at[k]];
            const double *ct = t.cosines_t[at[k]];
            for (int x = 0; x < 8; ++x) acc[x] += ct[x] * w;
        }
        for (int x = 0; x < 8; ++x) rows[v][x] = acc[x];
    }
    for (int y = 0; y < 8; ++y) {
        double acc[8] = {};
        for (int k = 0; k < live_rows; ++k) {
            const double cy = t.cosines[y][live[k]];
            const double *r = rows[live[k]];
            for (int x = 0; x < 8; ++x) acc[x] += cy * r[x];
        }
        for (int x = 0; x < 8; ++x) out[y * 8 + x] = static_cast<std::int16_t>(std::clamp(static_cast<int>(std::floor(acc[x] + 0.5)), -256, 255));
    }
}

#if defined(__x86_64__) || defined(__i386__)

// The same arithmetic as idct_plain, written out in AVX2: every output is the same chain of double multiplications and additions in the
// same order (a multiplication and then an addition, never a fused one: the build uses -ffp-contract=off, and the intrinsics below are
// separate instructions anyway), started from +0.0, so every sum is the same double. What is faster:
// - the zero test of a row is one compare of its eight coefficients and a bit mask, walked lowest bit first (the order of the coefficients);
// - each sum of eight lives in two registers for the whole chain instead of going through memory;
// - the second pass does two output rows at a time, so each loaded row of the first pass serves both;
// - the rounding, clamping and narrowing to 16 bits are done four pixels at a time: floor(x + 0.5) is the same instruction family as
//   std::floor, and clamping the whole-number double to -256..255 before turning it into an integer gives the same number as turning
//   it into an integer and clamping after (every sum is far inside the int range: 64 terms of at most 2048 x 0.5).
__attribute__((target("avx2")))
static void idct_avx2(const int *in, std::int16_t *out) {
    const Cosines &t = tables();
    alignas(32) double rows[8][8];
    int live[8], live_rows = 0;
    const __m256i zero = _mm256_setzero_si256();
    for (int v = 0; v < 8; ++v) {
        const int *row = in + v * 8;
        const __m256i r = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(row));
        unsigned mask = ~static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(r, zero)))) & 0xFFu;
        if (!mask) continue;  // an all-zero row adds nothing in the second pass either
        live[live_rows++] = v;
        __m256d lo = _mm256_setzero_pd(), hi = _mm256_setzero_pd();
        do {
            const int u = __builtin_ctz(mask);
            mask &= mask - 1;
            const __m256d w = _mm256_set1_pd(static_cast<double>(row[u]));
            lo = _mm256_add_pd(lo, _mm256_mul_pd(_mm256_load_pd(t.cosines_t[u]), w));
            hi = _mm256_add_pd(hi, _mm256_mul_pd(_mm256_load_pd(t.cosines_t[u] + 4), w));
        } while (mask);
        _mm256_store_pd(rows[v], lo);
        _mm256_store_pd(rows[v] + 4, hi);
    }
    if (!live_rows) {  // every sum is +0.0, and floor(0.0 + 0.5) is 0
        std::fill(out, out + 64, std::int16_t{0});
        return;
    }
    const __m256d half = _mm256_set1_pd(0.5), low = _mm256_set1_pd(-256.0), high = _mm256_set1_pd(255.0);
    const auto finish = [&](__m256d a, __m256d b, std::int16_t *dst) __attribute__((target("avx2"))) {
        a = _mm256_min_pd(_mm256_max_pd(_mm256_floor_pd(_mm256_add_pd(a, half)), low), high);
        b = _mm256_min_pd(_mm256_max_pd(_mm256_floor_pd(_mm256_add_pd(b, half)), low), high);
        const __m128i packed = _mm_packs_epi32(_mm256_cvttpd_epi32(a), _mm256_cvttpd_epi32(b));
        _mm_storeu_si128(reinterpret_cast<__m128i *>(dst), packed);
    };
    for (int y = 0; y < 8; y += 2) {
        __m256d lo0 = _mm256_setzero_pd(), hi0 = _mm256_setzero_pd(), lo1 = _mm256_setzero_pd(), hi1 = _mm256_setzero_pd();
        for (int k = 0; k < live_rows; ++k) {
            const int v = live[k];
            const __m256d rlo = _mm256_load_pd(rows[v]), rhi = _mm256_load_pd(rows[v] + 4);
            const __m256d c0 = _mm256_set1_pd(t.cosines[y][v]), c1 = _mm256_set1_pd(t.cosines[y + 1][v]);
            lo0 = _mm256_add_pd(lo0, _mm256_mul_pd(c0, rlo));
            hi0 = _mm256_add_pd(hi0, _mm256_mul_pd(c0, rhi));
            lo1 = _mm256_add_pd(lo1, _mm256_mul_pd(c1, rlo));
            hi1 = _mm256_add_pd(hi1, _mm256_mul_pd(c1, rhi));
        }
        finish(lo0, hi0, out + y * 8);
        finish(lo1, hi1, out + y * 8 + 8);
    }
}

// Keep the general SIMD kernel unchanged: support-aware dispatch never
// enters this specialized path for inputs varying along both axes.
__attribute__((target("avx2"), noinline))
static void idct_axis_avx2(const int *in, std::int16_t *out, bool horizontal) {
    const Cosines &t = tables();
    const double dc = t.cosines[0][0];
    const __m256d zero = _mm256_setzero_pd();
    __m256d lo = zero, hi = zero;
    if (horizontal) {
        for (int u = 0; u < 8; ++u) if (in[u]) {
            const __m256d w = _mm256_set1_pd(static_cast<double>(in[u]));
            lo = _mm256_add_pd(lo, _mm256_mul_pd(_mm256_load_pd(t.cosines_t[u]), w));
            hi = _mm256_add_pd(hi, _mm256_mul_pd(_mm256_load_pd(t.cosines_t[u] + 4), w));
        }
        const __m256d c = _mm256_set1_pd(dc);
        lo = _mm256_add_pd(zero, _mm256_mul_pd(lo, c));
        hi = _mm256_add_pd(zero, _mm256_mul_pd(hi, c));
    } else {
        for (int v = 0; v < 8; ++v) if (in[v * 8]) {
            const __m256d w = _mm256_set1_pd(0.0 + dc * in[v * 8]);
            lo = _mm256_add_pd(lo, _mm256_mul_pd(_mm256_load_pd(t.cosines_t[v]), w));
            hi = _mm256_add_pd(hi, _mm256_mul_pd(_mm256_load_pd(t.cosines_t[v] + 4), w));
        }
    }
    const __m256d half = _mm256_set1_pd(0.5), low = _mm256_set1_pd(-256.0), high = _mm256_set1_pd(255.0);
    lo = _mm256_min_pd(_mm256_max_pd(_mm256_floor_pd(_mm256_add_pd(lo, half)), low), high);
    hi = _mm256_min_pd(_mm256_max_pd(_mm256_floor_pd(_mm256_add_pd(hi, half)), low), high);
    const __m128i pixels = _mm_packs_epi32(_mm256_cvttpd_epi32(lo), _mm256_cvttpd_epi32(hi));
    if (horizontal) {
        for (int y = 0; y < 8; ++y) _mm_storeu_si128(reinterpret_cast<__m128i *>(out + y * 8), pixels);
    } else {
        std::int16_t column[8];
        _mm_storeu_si128(reinterpret_cast<__m128i *>(column), pixels);
        for (int y = 0; y < 8; ++y) std::fill_n(out + y * 8, 8, column[y]);
    }
}

__attribute__((target("avx2")))
static void idct_low_pair_avx2(const int *in, std::int16_t *out) {
    const Cosines &t = tables();
    const double dc = t.cosines[0][0];
    const __m256d a = _mm256_set1_pd(dc * in[0]), b = _mm256_set1_pd(in[1]);
    const __m256d c = _mm256_set1_pd(dc * in[8]), d = _mm256_set1_pd(in[9]);
    const __m256d e = _mm256_set1_pd(in[63]), k = _mm256_set1_pd(dc);
    __m256d base[2], row1[2], row7[2];
    for (int h = 0; h < 2; ++h) {
        const __m256d cx = _mm256_load_pd(t.cosines_t[1] + h * 4);
        base[h] = _mm256_mul_pd(k, _mm256_add_pd(a, _mm256_mul_pd(cx, b)));
        row1[h] = _mm256_add_pd(c, _mm256_mul_pd(cx, d));
        row7[h] = _mm256_mul_pd(_mm256_load_pd(t.cosines_t[7] + h * 4), e);
    }
    for (int y = 0; y < 8; ++y) {
        const __m256d c1 = _mm256_set1_pd(t.cosines_t[1][y]), c7 = _mm256_set1_pd(t.cosines_t[7][y]);
        __m128i pixels[2];
        for (int h = 0; h < 2; ++h) {
            __m256d z = _mm256_add_pd(base[h], _mm256_mul_pd(c1, row1[h]));
            z = _mm256_add_pd(z, _mm256_mul_pd(c7, row7[h]));
            z = _mm256_floor_pd(_mm256_add_pd(z, _mm256_set1_pd(0.5)));
            pixels[h] = _mm256_cvttpd_epi32(z);
        }
        // The decoder domain is far inside int32. Saturating to int16 before
        // clamping to the smaller pixel interval is exactly the same clamp.
        const __m128i packed = _mm_packs_epi32(pixels[0], pixels[1]);
        const __m128i bounded = _mm_min_epi16(_mm_max_epi16(packed, _mm_set1_epi16(-256)), _mm_set1_epi16(255));
        _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 8 * y), bounded);
    }
}

void idct_low_pair(const int *in, std::int16_t *out) {
    using Transform = void (*)(const int *, std::int16_t *);
    static const Transform transform = has_avx2() ? idct_low_pair_avx2 : idct_low_pair_plain;
    transform(in, out);
}

void idct_dc_axis(const int *in, std::int16_t *out, bool horizontal) {
    using Transform = void (*)(const int *, std::int16_t *, bool);
    static const Transform transform = has_avx2() ? idct_axis_avx2 : idct_dc_axis_plain;
    transform(in, out, horizontal);
}

void idct(const int *in, std::int16_t *out) {
    // Select once without raising the minimum ISA of the executable.
    // In particular, an AVX2-capable Deck/desktop uses the native kernel even
    // when the portable runtime was built without -march=native.
    using Transform = void (*)(const int *, std::int16_t *);
    static const Transform transform = has_avx2() ? idct_avx2 : static_cast<Transform>(idct_plain);
    transform(in, out);
}

#else

void idct_low_pair(const int *in, std::int16_t *out) { idct_low_pair_plain(in, out); }
void idct(const int *in, std::int16_t *out) { idct_plain(in, out); }
void idct_dc_axis(const int *in, std::int16_t *out, bool horizontal) { idct_dc_axis_plain(in, out, horizontal); }

#endif

}  // namespace ps2::ipu

