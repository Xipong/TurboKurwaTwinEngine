#include "ps2/source_material_program.hpp"

// Only the common GS registers are required. The adapter supplies the width
// of the actual target separately, including when it changes between draws.
struct State {
    std::uint64_t scanmsk{},texa{},fogcol{},colclamp{},pabe{};
};
struct Context {
    std::uint64_t tex0{},tex1{},clamp{},scissor{},alpha{},test{},fba{},frame{},zbuf{};
};

namespace hw=ps2::renderer::gpu::hw;
using ps2::renderer::material_program::base_program;
static_assert(hw::scene_x_projection(1.f)==0u && hw::scene_x_projection(.75f)==1u &&
              hw::scene_x_projection(.5f)==0x3f000000u);
static_assert(hw::kSceneRasterWords==25 && hw::raster_word::count==44);

// Start with raw TEST, FRAME and ZBUF. The extended draw has deliberately
// nonzero parameters after the 25-word source program.
static bool attachment_writes() {
    constexpr unsigned z=1u<<16,always=z|(1u<<17),gequal=z|(2u<<17),date=1u<<14;
    struct Case { unsigned test,format,mask;bool zmask,color,depth,needs_depth; };
    constexpr Case cases[]{
        {0,0,0,false,true,false,false},
        {z,0,0,false,false,false,false},
        {always,0,~0u,false,false,true,true},
        {always,0,~0u,true,false,false,false},
        {gequal,0,0,true,true,false,true},
        {gequal,0,~0u,true,false,false,false},
        {gequal|date,1,0,false,false,false,false},
        {always,1,0xffffffu,true,false,false,false},
        {always,0,0xffffffu,true,true,false,false},
        {gequal|1u,0,0,false,false,false,false}, // KEEP
        {gequal|0x1001u,0,0,false,true,false,true}, // FB_ONLY
        {gequal|0x2001u,0,0,false,false,true,true}, // ZB_ONLY
        {gequal|0x2001u,0,0,true,false,false,false},
        {gequal|0x3001u,0,0xffffffu,false,false,false,false}, // RGB_ONLY
        {gequal|0x3001u,0,0xfffffeu,false,true,false,true},
        {gequal|0x3003u,0,0xffffffu,false,true,true,true}, // ATST ALWAYS
        {z,2,~0u,false,true,true,true}, // packed formats remain conservative
    };
    for(const auto &c:cases) {
        Context context;
        context.test=c.test;
        context.frame=(std::uint64_t(c.format)<<24)|(std::uint64_t(c.mask)<<32);
        context.zbuf=std::uint64_t(c.zmask)<<32;
        const auto program=base_program(State{},0,context,640);
        std::array<std::uint32_t,44> draw;
        draw.fill(~0u);
        std::copy(program.setup.begin(),program.setup.end(),draw.begin());
        const std::uint32_t *inputs[]{program.setup.data(),draw.data()};
        for(const auto *s:inputs) {
            const auto writes=hw::scene_attachment_writes(s);
            if(writes.color!=c.color || writes.depth!=c.depth || writes.needs_depth!=c.needs_depth ||
               writes.any()!=(c.color||c.depth))return false;
        }
    }
    return true;
}

// Shader ABI for a 32 x 8 image. Check exact packed words independently
// of the C++ field offsets, including invalid regions and both repeat axes.
static bool triangle_address() {
    struct Case { unsigned modes,u0,u1,v0,v1;std::array<std::uint32_t,6> chart; };
    constexpr Case cases[]{
        {4,2,9,1,5,{31,~0u,0xffff0000u,7u<<16,0,1}},
        {1,2,9,1,5,{~0u,7,31u<<16,0xffff0000u,0,1}},
        {10,2,9,1,5,{~0u,~0u,0x90002,0x50001,0,7}},
        {15,3,8,2,4,{3,2,0xffff0000u,0xffff0000u,0x40008,0}},
        {2,9,2,1,5,{~0u,7,0x20009,0xffff0000u,0,2}},
        {8,2,9,1,8,{31,~0u,0xffff0000u,0x80001,0,4}},
    };
    for(const auto &c:cases) {
        Context context;
        context.tex0=(5ull<<26)|(3ull<<30);
        context.clamp=c.modes|(c.u0<<4)|(c.u1<<14)|(std::uint64_t(c.v0)<<24)|(std::uint64_t(c.v1)<<34);
        const auto program=base_program(State{},16,context,640);
        std::array<std::uint32_t,44> draw;
        draw.fill(0xa5a5a5a5u);
        std::copy(program.setup.begin(),program.setup.end(),draw.begin());
        auto expected=draw;
        std::copy(c.chart.begin(),c.chart.end(),expected.begin()+26);
        hw::compile_triangle_address(draw);
        if(draw!=expected)return false;
    }
    return true;
}

// One sampler must serve both magnification and minification. MMIN's low
// bit selects mip interpolation for modes 2..5, not the texel filter.
static bool single_filter() {
    struct Case { bool fixed; unsigned bias,mag,min,top; bool linear; };
    constexpr Case cases[]{
        {true,0xfff,0,5,0,false}, // fixed -1/16: MMAG only
        {true,0xfff,1,5,0,true},
        {true,0,0,1,0,false},
        {true,0,1,0,0,true},
        {true,1,1,0,0,false},     // minification, still level zero
        {true,1,0,1,0,true},
        {true,1,0,4,0,true},      // bilinear even before rounding up a level
        {true,16,0,2,1,false},
        {true,16,0,3,1,false},    // exact level: point texels, no mip blend
        {true,17,0,3,2,true},     // keep inter-level filtering available
        {true,49,0,3,3,false},    // clamped to MXL
        {true,17,0,5,2,true},
        {false,0,0,0,0,false},
        {false,0,1,1,0,true},
        {false,0,1,0,0,true},     // varying Q can select either filter
        {false,0,0,1,0,true},
        {false,0,0,2,3,false},
        {false,0,0,3,3,true},
        {false,0,0,4,3,true},
    };
    ps2::renderer::material_program::Compiler compiler;
    Context context;
    context.tex0=(3ull<<26)|(3ull<<30);
    for(const auto &c:cases) {
        context.tex1=unsigned(c.fixed)|(3u<<2)|(c.mag<<5)|(c.min<<6)|(std::uint64_t(c.bias)<<32);
        const auto &program=compiler.acquire(State{},16,context,640);
        if(program.mip_top!=c.top || program.single_filter_linear()!=c.linear)return false;
    }
    return true;
}

int main() {
    using Raster=ps2::renderer::gpu::hw::SceneRasterState;
    ps2::renderer::material_program::Compiler compiler;
    State state;
    Context context;
    context.tex0=(0x13ull<<20)|(7ull<<26)|(6ull<<30);
    context.tex1=1u|(3u<<2)|(5u<<6)|(17ull<<32); // fixed 1 + 1/16, trilinear
    context.zbuf=1u<<24;
    const auto first=compiler.acquire(state,16,context,640);
    if(first.setup[Raster::target_width]!=640 || first.setup[Raster::maximum_depth]!=0xffffff ||
       first.setup[Raster::texture_psm]!=0x13 || first.setup[Raster::texture_log2_extent]!=0x607 ||
       !first.selects_mip() || first.mip_top!=2 || first.mip_policy!=0x801100a7u)return 1;

    // Rebinding the image leaves the program intact. Per-draw alpha values
    // must still be written even when every cached register bit is unchanged.
    context.tex0|=37;
    context.alpha=0x40ull<<32;
    state.texa=(0x90ull<<32)|0x20;
    auto expected=first.setup;
    expected[Raster::blend_fixed_alpha]=0x40;
    expected[Raster::texture_alpha]=0x9020;
    if(compiler.acquire(state,16,context,640).setup!=expected)return 2;
    expected[Raster::target_width]=1280;
    if(compiler.acquire(state,16,context,1280).setup!=expected)return 3;

    // A fixed negative bias uses magnification even with a mip chain.
    context.tex1=1u|(3u<<2)|(5u<<6)|(0xfffull<<32);
    const auto &magnify=compiler.acquire(state,16,context,1280);
    if(magnify.selects_mip() || magnify.mip_top)return 4;
    const auto &plain=compiler.acquire(state,0,context,1280);
    if(plain.mip_policy || plain.mip_top || (plain.setup[Raster::draw_flags]&Raster::texturing))return 5;
    if(!attachment_writes())return 6;
    if(!triangle_address())return 7;
    if(!single_filter())return 8;
    return 0;
}
