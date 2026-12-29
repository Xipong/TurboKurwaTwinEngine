#include "ps2/vu1_efu.hpp"
#include "ps2/vu_lighting.hpp"
#include "ps2/vu_matrix.hpp"
#include "ps2/vertex_channels.hpp"
#include <cassert>
#include <cstdio>
#include <random>

using namespace ps2;
using namespace ps2::vu_math;
using namespace ps2::vuops;

namespace {
Vec reference(const Mat &m, const Vec &p, unsigned terms=4) {
    Vec out;
    for (unsigned lane = 0; lane < 4; ++lane) {
        auto x = fp::mul(m[0][lane], p[0]);
        for (unsigned col = 1; col < terms; ++col)
            x = fp::add(x, fp::mul(m[col][lane], p[col]));
        out[lane] = x;
    }
    return out;
}

void check(const Mat &a, const Mat &b) {
    const auto product = multiply(a, b);
    const auto floats = std::bit_cast<FloatMat>(a);
    assert(std::bit_cast<Mat>(multiply(floats, std::bit_cast<FloatMat>(b))) == product);
    for (unsigned i = 0; i < 4; ++i) {
        const auto expected = reference(a, b[i]);
        assert(product[i] == expected);
        assert(from_float(transform(floats, to_float(b[i]))) == expected);
        auto direction = reference(a, b[i], 3);
        direction[3] = 0;
        auto position = expected;
        position[3] = fp::kOne;
        assert(from_float(transform_xyz<3>(floats, to_float(b[i]))) == direction);
        assert(from_float(transform_xyz(floats, to_float(b[i]))) == position);
    }
}

void lighting(const Mat &matrix, const Vec &point) {
    const auto v = std::bit_cast<v4u>(point);
    const auto col = [&](unsigned i) { return std::bit_cast<v4u>(matrix[i]); };
    const LightBasis basis(col(0), col(1), col(2));
    const LightPalette palette(col(0), col(1), col(2), col(3));
    const auto xy = vmadd(vmul(col(0), vsplat(v[0])), col(1), vsplat(v[1]));
    assert(std::bit_cast<Vec>(basis.xy(v)) == std::bit_cast<Vec>(xy));
    const auto normal = vmadd(xy, col(2), vsplat(v[2]));
    assert(std::bit_cast<Vec>(basis.transform(v)) == std::bit_cast<Vec>(normal));
    auto color = col(3);
    for (unsigned i = 0; i < 4; ++i)
        color = vmadd(color, col(i), vsplat(v[i]));
    assert(std::bit_cast<Vec>(palette.accumulate(col(3), v)) == std::bit_cast<Vec>(color));
}
}

int main() {
    constexpr auto one = fp::kOne;
    const Mat identity{{{one,0,0,0},{0,one,0,0},{0,0,one,0},{0,0,0,one}}};
    const Mat edges{{{0x00800000u,0x7f800000u,0x7fffffffu,0xff800000u},
                     {0x3f7fffffu,0x7f7fffffu,0x80000000u,one},
                     {0x807fffffu,0x7fffffu,0u,0x80000001u},
                     {0xfeffffffu,0x01000000u,0x3f800001u,0xbf800001u}}};
    constexpr Vec words{0xabcdef11, 0x100u, 0xfffffffeu, 0x580u};
    static_assert(mesh::pack_rgba8(words) == 0x80fe0011u);
    unsigned loads = 0;
    const auto packed = mesh::read_rgba8(0x108, [&](unsigned addr) {
        assert(addr == 0x108 + 4*loads && loads < 4);
        return words[loads++];
    });
    assert(loads == 4 && packed == 0x80fe0011u);
    const FloatMat affine{{{2,0,0,0},{0,4,0,0},{0,0,-1,0},{2,8,7,1}}};
    const auto inverse = inverse_affine(affine, true);
    assert((inverse[3] == FloatVec{-1,-2,7,1}));
    assert((inverse[0][0] == .5f && inverse[1][1] == .25f && inverse[2][2] == -1.f));
    const FloatMat rigid{{{0,1,0,0},{-1,0,0,0},{0,0,1,0},{2,8,7,1}}};
    assert((inverse_affine(rigid, false)[3] == FloatVec{-8,2,-7,1}));
    const FloatMat zero_row{{{-0.f,0,0,0},{-0.f,1,0,0},{-0.f,0,1,0},{1,0,0,1}}};
    assert(from_float(transform_xyz<3>(zero_row, {1,1,1,0}))[0] == fp::kSign);
    auto single = identity;
    single[0][2] = 0x7f800001u;
    check(single, identity);
    check(edges, identity);
    check(edges, edges);
    const auto p = project(identity, {one, 0x40400000u, 0x40a00000u, 0x40000000u});
    assert((p.integer == Vec{8,24,2,2}));
    assert(p.reciprocal == 0x3f000000u);
    assert((std::bit_cast<Vec>(clamp_color(v4u{0xbf800000u, 0x40400000u, 0x43800000u, one},
                                            vsplat(0x437f0000u))) == Vec{0,3,255,1}));
    assert(power(vsplat(0x40000000u), 3)[0] == 0x43800000u);
    assert(sum3(v4u{one,one,one,0xffffffffu})[0] == 0x40400000u);

    // 1 / length(1,2,3) uses a truncated root and ignores the W lane.
    Vu0Regs regs{};
    auto &direction = regs.vf[2];
    assert(efu_inverse_length(direction) == fp::kAbs);
    direction.w[0] = one;
    direction.w[1] = 0x40000000u;
    direction.w[2] = 0x40400000u;
    direction.w[3] = 0xffffffffu;
    assert(efu_inverse_length(direction) == 0x3e88d677u);
    efu(regs, 0x73, 2, 0);
    assert(regs.p == 0x3e88d677u);

    // One ULP between rounded lighting and truncating clip arithmetic.
    const auto x = 0x3f800a00u;
    assert(vmul(vsplat(x), vsplat(x))[0] == fp::mul(x, x) + 1);
    std::mt19937 rng(789);
    for (unsigned n = 0; n < 4096; ++n) {
        Mat left, right;
        for (auto *m : {&left, &right})
            for (auto &row : *m)
                for (auto &lane : row)
                    lane = n & 1 ? rng() : ((rng() & 0x807fffffu) | ((119u + rng() % 17) << 23));
        check(left, right);
        lighting(left, right[0]);
    }
    std::puts("VU matrix and lighting arithmetic passed");
}
