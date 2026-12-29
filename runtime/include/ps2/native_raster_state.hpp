#pragma once

#include <array>
#include <bit>
#include <cstdint>

namespace ps2::renderer::gpu::hw {

// Shared raster_sampling.glsl projection encoding. Classic and 16:9
// carry integer phase tags. Other charts preserve the binary32 scale.
constexpr std::uint32_t scene_x_projection(float scale) noexcept {
    return scale==1.f ? 0u : scale==.75f ? 1u : std::bit_cast<std::uint32_t>(scale);
}

// Only the first 25 shader words come from the source material. Native
// charts and per-primitive parameters are appended by the drawing owner.
inline constexpr unsigned kSceneRasterWords = 25;
// Native surface layout metadata, not a guest PSM. CT16/16S materials
// continue to classify and execute with their original PSM.
inline constexpr unsigned kNativeFullRgb = 0x100u;

// The GPU setup is the source program followed immediately by the draw's
// sampling chart, depth, composition and optional replacement descriptor.
// screen_setup.glsl uses this same stride for indexed screen draws.
namespace raster_word {
enum : unsigned {
    source_flags=kSceneRasterWords, chart,
    depth=chart+6, sloped_depth, projection, attachment, mip_policy,
    replacement, count=replacement+7,
    uniform_mode=replacement, uniform_texel=uniform_mode+1
};
static_assert(count==44);
}

// The raster classifier and shaders use the same fixed word layout. Keep
// its named fields at the CPU boundary and the upload layout contiguous.
struct SceneRasterState {
    enum Word : unsigned {
        draw_flags = 0, full_rgb_target = 1, target_width = 2, color_psm = 3, color_write_mask = 4,
        depth_psm = 6, test_blend_sample_modes = 7, alpha_reference = 8,
        blend_fixed_alpha = 9, scissor_x = 10, scissor_y = 11,
        texture_psm = 14, texture_log2_extent = 15, palette_offset = 16,
        palette_flags = 17, wrap_x = 18, wrap_y = 19, texture_alpha = 20,
        fog_rgb = 21, maximum_depth = 23, texture_color_mask = 24
    };
    static constexpr unsigned texturing = 2u;
    std::array<std::uint32_t,kSceneRasterWords> words{};
    std::uint32_t *data() { return words.data(); }
    const std::uint32_t *data() const { return words.data(); }
    std::uint32_t &operator[](Word field) { return words[field]; }
    std::uint32_t operator[](Word field) const { return words[field]; }
    bool textured() const { return (words[draw_flags] & texturing) != 0; }
};
static_assert(sizeof(SceneRasterState) == kSceneRasterWords * sizeof(std::uint32_t));

struct SceneWrites {
    bool color{},depth{},needs_depth{};
    constexpr bool any() const noexcept { return color||depth; }
};

// Both a source program and a draw setup start with the same raster words.
// A masked Z write can still require the previous depth for a color test.
constexpr SceneWrites scene_attachment_writes(const std::uint32_t *s) noexcept {
    using R=SceneRasterState;
    constexpr unsigned zmsk=32u,ate=64u,date=128u,zte=512u;
    const auto flags=s[R::draw_flags],modes=s[R::test_blend_sample_modes];
    const auto format=s[R::color_psm],ztst=(modes>>8)&3u;
    const bool depth_test=(flags&zte) && ztst>1;
    bool depth=(flags&(zte|zmsk))==zte;
    // Keep both potential dependencies for formats without a proven mask.
    if(format>1)return {true,depth,depth||depth_test};
    if((flags&date) && format==1)return {}; // CT24 has no destination alpha.
    if((flags&zte) && !ztst)return {}; // ZTST NEVER
    std::uint32_t mask=format==1 ? 0xffffffu : ~0u;
    if((flags&ate) && !(modes&7u)) { // ATST NEVER
        switch((modes>>4)&3u) {
        case 0: return {}; // KEEP
        case 1: depth=false;break; // FB_ONLY
        case 2: return {false,depth,depth}; // ZB_ONLY
        case 3: depth=false;mask=0xffffffu;break; // RGB_ONLY
        }
    }
    const bool color=(s[R::color_write_mask]&mask)!=mask;
    return {color,depth,depth || (color && depth_test)};
}

// Compile WMS/WMT once for a decoded level-zero triangle. The Vulkan
// sampler uses the six chart words for exact taps and linear eligibility.
constexpr void compile_triangle_address(std::array<std::uint32_t,raster_word::count> &words) noexcept {
    using R=SceneRasterState;
    unsigned eligible=1,regions=0,bits=0;
    for(unsigned axis=0;axis<2;++axis) {
        const auto mode=(words[R::test_blend_sample_modes]>>(24+2*axis))&3u;
        const auto size=1u<<((words[R::texture_log2_extent]>>(8*axis))&15u);
        const auto limits=words[R::wrap_x+axis],lo=limits&65535u,hi=limits>>16;
        words[raster_word::chart+axis]=mode==0 ? size-1 : mode==3 ? lo : ~0u;
        words[raster_word::chart+2+axis]=mode==1 ? (size-1)<<16 : mode==2 ? limits : 0xffff0000u;
        if(mode==3)bits|=hi<<(16*axis);
        if(mode==2)regions|=2u<<axis;
        if(mode==3 || (mode==2 && (lo>hi || hi>=size)))eligible=0;
    }
    words[raster_word::chart+4]=bits;
    words[raster_word::chart+5]=eligible|regions;
}

} // namespace ps2::renderer::gpu::hw
