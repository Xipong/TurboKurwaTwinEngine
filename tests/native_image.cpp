#include "native_image_views.hpp"
#include "native_texture_opacity.hpp"
#include "replacement_digest.hpp"
#include "ps2/capture_tiles.hpp"

#include <cassert>

namespace image=ps2::renderer::gpu::hw::native_image;
namespace replacement=ps2::renderer::gpu::replacement;

// Packet readers and ordered uploads of the same pixels must publish the
// same bytes and filename, even for an odd number of four-bit indices.
static void capture_and_upload() {
    const auto captured=image::capture_level({3,1,0x14},[](unsigned x,unsigned){return 1+x;});
    assert(captured.complete() && captured.source_bytes().size()==2);
    assert(captured.source_bytes()[0]==0x21 && captured.source_bytes()[1]==3);
    const std::uint8_t indices[]{1,2,3};
    const auto digest=replacement::level_digest(captured,3,1,{});
    assert(digest && *digest==XXH3_64bits(indices,3));
    image::Registry registry;
    const auto uploaded=registry.upload({1},{3,1,0x14},std::array<std::uint8_t,2>{0x21,0xf3});
    assert(uploaded && replacement::level_digest(*uploaded,3,1,{})==digest);
    assert(!replacement::level_digest(captured,4,1,{}));
    assert(!replacement::level_digest(captured,3,1,{0,1,3,1}));
    for (unsigned format:{0u,1u,2u,0x13u}) {
        const auto level=image::capture_level({7,2,format},[](unsigned x,unsigned y){return 0x80412200u+x+7*y;});
        const auto mask=0xffffffffu>>(32-image::bits_per_sample(format));
        assert(level.complete() && level.sample(13)==(0x8041220du&mask));
    }
}

// Expanding TEXA before hashing must select precisely the same palette as
// sampling the immutable view. Changing one palette leaves the old draw valid.
static void palette_publication() {
    const std::array<std::uint8_t,1> packed{0x10};
    std::array<std::uint32_t,16> palette{};
    palette[1]=0x801f;
    const auto publish=[&](image::Registry &registry) {
        const auto level=image::capture_level({16,1,2},[&](unsigned x,unsigned){return palette[x];});
        registry.upload({2},{16,1,2},level.source_bytes());
    };
    image::Registry registry;
    registry.upload({1},{2,1,0x14},packed);
    publish(registry);
    image::TextureViews views(registry);
    const image::TextureSelection selection{.image={1},.palette={{2},0,16,0,0,image::PaletteOrder::linear},
        .width=2,.height=1,.format=0x14,.palette_format=2,.texa=0x8040,.aem=true};
    const auto old=views.resolve(selection);
    assert(old && views.resolve(selection)==old);
    const auto digest=replacement::level_digest(*old->images[0],2,1,{});
    assert(digest);
    constexpr std::uint64_t tex0=(0x14ull<<20)|(1ull<<26),texa=(128ull<<32)|0x8040;
    const auto key=replacement::lookup_name(*digest,tex0,texa,{},2,palette);
    std::array<std::uint32_t,16> expanded{};
    expanded[1]=0x800000f8;
    assert(!key.empty() && key==replacement::lookup_name(*digest,tex0,texa,{},0,expanded));
    assert(replacement::lookup_name(*digest,tex0,texa,{},0,std::span(expanded).first(15)).empty());
    palette[1]=0x03e0;
    publish(registry);
    const auto next=views.resolve(selection);
    assert(next && old!=next && old->images[0]==next->images[0] && old->key()!=next->key());
    const auto colors=[&](const auto &texture) {
        return image::decode(*texture->images[0],texture->palette.get(),texa,true,2,1,2);
    };
    assert(colors(old)==std::vector<std::uint32_t>({0,0x800000f8}));
    assert(colors(next)==std::vector<std::uint32_t>({0,0x4000f800}));
    assert(key!=replacement::lookup_name(*digest,tex0,texa,{},2,palette));
}

static void palette_layouts() {
    namespace gs=ps2::gs;
    using ps2::scene_source::PaletteSource;
    assert(!PaletteSource::for_texture({2},0));
    PaletteSource tail{{2},508,8};
    assert(tail.valid_extent());
    tail.first=512;
    assert(!tail.valid_extent());
    tail.first=0;tail.count=513;
    assert(!tail.valid_extent());
    tail.count=0;
    assert(!tail.valid_extent());
    for(unsigned psm=0;psm<64;++psm) {
        const auto expected=psm==19 || psm==27 ? 256u : psm==20 || psm==36 || psm==44 ? 16u : 0u;
        assert(gs::palette_entries(psm)==expected);
        assert(gs::is_indexed(psm)==(expected!=0));
        assert(gs::is_four(psm)==(expected==16));
        assert(gs::is_eight(psm)==(expected==256));
    }
    // Each two-row block stores four groups of eight. Check the physical
    // address and the actual published palette against the same fixed map.
    constexpr unsigned offsets[]{0,16,8,24};
    image::Registry registry;
    auto physical=image::capture_level({16,16,0},[](unsigned x,unsigned y){return 16*y+x;});
    const auto palette=registry.load_palette(physical,{{2},0,256,0,0,image::PaletteOrder::index8});
    assert(palette && palette->covers(256));
    for(unsigned i=0;i<256;++i) {
        const unsigned expected=i/32*32+offsets[i/8%4]+i%8;
        const auto [x,y]=gs::csm1_position(i,true);
        assert(x==expected%16 && y==expected/16);
        assert(palette->entries[i]==expected);
    }
    const auto small=registry.load_palette(physical,{{2},240,16,0,0,image::PaletteOrder::index4});
    assert(small && small->covers(16));
    for(unsigned i=0;i<16;++i) {
        const auto [x,y]=gs::csm1_position(i,false);
        assert(x==i%8 && y==i/8);
        assert(small->entries[i]==i%8+16*(i/8));
    }
    for(unsigned csa=0;csa<32;++csa) {
        for(const auto cpsm:{gs::PSMCT16,gs::PSMCT16S,gs::PSMCT32}) {
            const auto bank=cpsm==gs::PSMCT32 ? csa%16 : csa;
            const auto binding=(std::uint64_t(cpsm)<<51)|(std::uint64_t(csa)<<56);
            const auto smallRange=gs::clut_range(binding|(std::uint64_t(gs::PSMT4)<<20));
            const auto largeRange=gs::clut_range(binding|(std::uint64_t(gs::PSMT8)<<20));
            const auto smallSource=PaletteSource::for_texture({2},binding|(std::uint64_t(gs::PSMT4)<<20));
            const auto largeSource=PaletteSource::for_texture({2},binding|(std::uint64_t(gs::PSMT8)<<20));
            assert(smallSource.valid_extent() && smallSource.first==16*bank && smallSource.count==16);
            assert(largeSource.valid_extent() && largeSource.first==16*bank && largeSource.count==256);
            assert(smallSource.order==image::PaletteOrder::index4 && largeSource.order==image::PaletteOrder::index8);
            assert(registry.load_palette(physical,largeSource)==palette);
            assert(smallRange.first==16*bank && smallRange.count==16);
            assert(largeRange.first==16*bank && largeRange.count==(cpsm==gs::PSMCT32 ? 256-16*bank : 256));
        }
        for(const unsigned n:{16u,256u}) {
            const auto psm=n==16 ? gs::PSMT4 : gs::PSMT8;
            const auto linear=gs::clut_range((std::uint64_t(psm)<<20)|(1ull<<55)|(std::uint64_t(csa)<<56));
            const auto source=PaletteSource::for_texture({2},(std::uint64_t(psm)<<20)|(1ull<<55)|(std::uint64_t(csa)<<56));
            assert(source.valid_extent() && source.first==16*csa && source.count==n && source.order==image::PaletteOrder::linear);
            assert(linear.first==16*csa && linear.count==n);
        }
    }
}

int main() {
    palette_layouts();
    capture_and_upload();
    palette_publication();
    namespace tiles=ps2::capture_tiles;
    static_assert(tiles::tile_count==1120 && tiles::tile_bytes==768);
    const tiles::CaptureChart grid{1280,896,2,1.f};
    assert(grid.sample_x(0)==0 && grid.sample_x(639)==1278 && grid.sample_y(447)==894);
}
