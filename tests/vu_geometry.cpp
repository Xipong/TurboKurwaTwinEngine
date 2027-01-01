#include "ps2/vu1_efu.hpp"
#include "ps2/vu_lighting.hpp"
#include "ps2/vu_matrix.hpp"
#include "ps2/vu_visibility.hpp"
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

void restricted_columns() {
    constexpr std::array<std::uint32_t,16> edge{0,fp::kSign,1,0x80000001u,
        0x007fffffu,0x807fffffu,0x00800000u,0x80800000u,fp::kOne,fp::kOne|fp::kSign,
        0x3f800001u,0x7f7fffffu,0x7f800000u,0xff800000u,0x7fffffffu,0xffffffffu};
    std::mt19937 rng(107);
    // All four ways of obtaining a zero (selected zero, denormal, signed
    // zero factor, product underflow) require the other product signs.
    for(unsigned n=0;n<8192;++n) {
        Mat left{},right{};
        for(auto &column:left)for(auto &lane:column)
            lane=n&1 ? edge[rng()%edge.size()] : rng();
        for(unsigned j=0;j<4;++j)right[j][j]=edge[(n+j)%edge.size()];
        if(n&2)right[3]={std::uint32_t(rng()),std::uint32_t(rng()),std::uint32_t(rng()),fp::kOne};
        if(n&4)right[1][0]=fp::kSign; // not canonical +0: unchanged general path
        const auto actual=multiply(left,right);
        for(unsigned j=0;j<4;++j)assert(actual[j]==reference(left,right[j]));
    }
    Mat negative{},identity{};
    for(auto &column:negative)column.fill(fp::kSign);
    for(unsigned i=0;i<4;++i)identity[i][i]=fp::kOne;
    assert(multiply(negative,identity)==negative);
    // One positive zero in a different column clears the all-negative sign.
    negative[1][0]=0;
    const auto product=multiply(negative,identity);
    for (const auto &column:product)assert(column[0]==0);
}

void strict_vu_planes() {
    // All other planes pass. The W boundary exercises the public predicate
    // against the actual subtract-and-flush semantics, not an IEEE compare.
    constexpr camera_projection::SceneAperture aperture{8,8,0,0,0,0,1};
    Projected p{};
    p.divided={fp::kOne,fp::kOne,fp::kOne,0};
    const auto check_words=[&](std::uint32_t a,std::uint32_t b) {
        p.clip[3]=a;
        assert(inside_projected(p,aperture,b) == (fp::key(fp::sub(a,b))>0));
    };
    constexpr std::array<std::uint32_t,5> fractions{0,1,0x3fffff,0x7ffffe,0x7fffff};
    for(unsigned e=0;e<256;++e) for(auto mantissa:fractions) {
        const auto magnitude=(e<<23)|mantissa;
        for(auto other:{magnitude,magnitude ? magnitude-1 : 0u,
                        magnitude<fp::kAbs ? magnitude+1 : fp::kAbs,0u,fp::kAbs})
            for(auto sa:{0u,fp::kSign}) for(auto sb:{0u,fp::kSign})
                check_words(magnitude|sa,other|sb);
    }
    std::mt19937 rng(266);
    for(unsigned i=0;i<16384;++i) {
        const auto a=std::uint32_t(rng()),b=std::uint32_t(rng());
        check_words(a,b);
        check_words(a&0x8fffffffu,b&0x8fffffffu); // both below the fast certificate
    }
}

void efu_length_words() {
    // Reference the three independent scalar multiplies and the original
    // left-associated VU adds. A host dot product rounds at different points.
    Vu0Regs r{};
    r.mac=0x5a5a; r.status=0x281; r.q=0xdeadbeef;
    auto check=[&](std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint32_t w) {
        auto &v=r.vf[2];
        v.w[0]=x; v.w[1]=y; v.w[2]=z; v.w[3]=w;
        auto sum=fp::add(fp::add(fp::mul(x,x),fp::mul(y,y)),fp::mul(z,z));
        const auto root=efu_root(sum);
        const std::uint32_t expected[]{sum,efu_reciprocal(sum),root,efu_reciprocal(root)};
        for(unsigned i=0;i<4;++i) {
            efu(r,0x70+i,2,0);
            assert(r.p==expected[i] && r.mac==0x5a5a && r.status==0x281 && r.q==0xdeadbeef);
        }
    };
    constexpr std::uint32_t frac[]{0u,1u,0x3504f2u,0x3504f3u,0x3504f4u,0x7fffffu};
    for(unsigned e=0;e<256;++e) for(auto f:frac) {
        const auto x=(e<<23)|f, y=(e<<23)|(0x7fffffu-f);
        check(x,fp::kSign|y,0,0xffffffffu);
        check(0,x|fp::kSign,x,0x7fffffffu);
        for(unsigned de:{1u,11u,12u,13u,23u,24u}) if(e>=de)
            check(x,y-(de<<23),x|fp::kSign,~x);
    }
    std::mt19937 g(10720);
    for(unsigned i=0;i<8192;++i) {
        const auto common=[&] { return (g()&0x807fffffu)|((119u+g()%17)<<23); };
        const auto x=g(),y=g(),z=g(),w=g();
        check(x,y,z,w);
        check(common(),common(),common(),w);
    }
}

void corner_visibility() {
    // (x,y,z,1) becomes (x,y,99,z). At z=2 the open XY window is
    // (-4,6) x (-2,8). Neither the stored W nor the output Z clips a point.
    const FloatMat matrix{{{1,0,0,0},{0,1,0,0},{0,0,0,1},{0,0,99,0}}};
    const FloatVec lower{-2,-1,0,1},upper{3,4,0,3};
    const auto outside=[&](const FloatVec &p) {return outside_xyw(p,p,matrix,lower,upper);};
    assert(!outside({5,7,2,-9}));
    assert(outside({0,0,1,0}) && outside({0,0,3,0}));
    assert(!outside({0,0,0x1.000002p0f,0}) && !outside({0,0,0x1.7ffffep1f,0}));
    assert(outside({-4,0,2,0}) && outside({6,0,2,0}));
    assert(outside({0,-2,2,0}) && outside({0,8,2,0}));
    assert(!outside_xyw({0,0,1,0},{0,0,2,0},matrix,lower,upper));
    assert(!outside_xyw({-5,0,1,0},{0,9,2,0},matrix,lower,upper));
    // The volume straddles the visible area, but every corner fails X.
    assert(outside_xyw({-10,-.5f,1.5f,0},{10,.5f,2.5f,0},matrix,lower,upper));

    // The VU truncates (1 + 0xa00 ulps)^2 to 0x3f801400. A rounded
    // host multiply gives one more ULP, incorrectly admitting equality.
    const auto w=std::bit_cast<float>(0x3f800a00u);
    const FloatVec edge{std::bit_cast<float>(0x3f801400u),0,w,0};
    assert(outside_xyw(edge,edge,matrix,lower,{w,4,0,3}));
    // Adjacent small normals differ by a subnormal, flushed on subtraction.
    const FloatVec tiny{0x1.000002p-125f,0,2,0};
    assert(outside_xyw(tiny,tiny,matrix,{0x1p-126f,-1,0,1},upper));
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
    strict_vu_planes();
    efu_length_words();
    corner_visibility();
    restricted_columns();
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
    constexpr camera_projection::SceneAperture window{4,3,8,16,0,0,1};
    const auto visible=[&](FloatVec v){return inside_projected(project(identity,from_float(v)),window,one);};
    assert(!inside_projected(p,window,one)); // X/W == 0.5 exactly on the left plane
    assert(visible({1.0001f,3,5,2})); // Same 12.4 coordinate as the edge
    assert(!visible({9,3,5,2}) && !visible({2,2,5,2}) && !visible({2,8,5,2}));
    assert(!visible({2,3,0,2}) && !visible({2,3,5,1}));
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
