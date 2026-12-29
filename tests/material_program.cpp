#include "ps2/source_material_program.hpp"

// Only the common GS registers are required. The adapter supplies the width
// of the actual target separately, including when it changes between draws.
struct State {
    std::uint64_t scanmsk{},texa{},fogcol{},colclamp{},pabe{};
};
struct Context {
    std::uint64_t tex0{},tex1{},clamp{},scissor{},alpha{},test{},fba{},frame{},zbuf{};
};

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
    return 0;
}
