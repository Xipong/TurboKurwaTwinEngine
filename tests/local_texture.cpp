#include "native_local_texture.hpp"
#include <cassert>

namespace gs=ps2::gs;
using namespace ps2::renderer::gpu::material;
using enum gs::Psm;

static gs::LocalMemory memory;
static std::array<std::uint32_t,512> palette;

int main() {
    const auto texture=[](unsigned psm,unsigned bp=0,unsigned tw=2,unsigned th=2) {
        return std::uint64_t(bp)|(1ull<<14)|(std::uint64_t(psm)<<20)|
               (std::uint64_t(tw)<<26)|(std::uint64_t(th)<<30)|(1ull<<34);
    };
    const auto layout=[](std::uint64_t t,std::uint64_t clamp=0,std::uint64_t texa=0) {
        return LocalTexture{{t,clamp,TextureFilter::nearest,false},texa,0,0,0};
    };
    LocalTextureCache<int> cache(true);
    int selected=0;
    const auto get=[&](const LocalTexture &t,unsigned epoch=1) {
        return cache.acquire(t,memory,palette,epoch,[&](const auto &,auto) { return ++selected; });
    };
    std::vector<std::uint32_t> pixels;
    const auto decode=[&](const LocalTexture &t) {
        const auto rev=get(t);
        t.decode(memory,rev->palette,pixels);
        return rev;
    };
    // A block-aligned base wraps into the first physical page. A changed
    // texel after the wrap must invalidate even an otherwise clean level.
    const auto base=layout(texture(PSMCT32,16383,6,6));
    memory.write_pixel(PSMCT32,16383,1,1,33,0x40112233);
    const auto first=decode(base);
    assert(pixels[33*64+1]==0x80112233 && first->source.size()==16384);
    assert(get(base)==first && cache.stats().cleanLevels==1);
    memory.write_pixel(PSMCT32,16383,1,1,33,0x40112233);
    assert(get(base)==first && cache.stats().memcmpArgBytes==8192);
    memory.write_pixel(PSMCT32,16383,1,1,33,0x80554433);
    assert(decode(base)!=first && pixels[33*64+1]==0xff554433);

    // High indices share 32-bit pages. CSM2 bank 31 straddles the end
    // of the palette and changing the wrapped portion is a source change.
    const auto high=layout(texture(PSMT8H,640,7,6)|(1ull<<55)|(31ull<<56));
    memory.write_pixel(PSMT8H,640,1,127,63,18);
    palette[2]=0x80123456;
    const auto indexed=decode(high);
    assert(indexed->source.size()==3*8192 && indexed->palette.size()==256);
    assert(pixels.back()==0xff123456);
    palette[300]=42;
    assert(get(high)==indexed);
    palette[2]=0x400000ff;
    assert(decode(high)!=indexed && pixels.back()==0x800000ff);
    for(const auto psm:{PSMT4,PSMT4HL,PSMT4HH,PSMT8,PSMT8H}) {
        const auto t=layout(texture(psm,128)|(2ull<<51),0,0x44ull<<32);
        memory.write_pixel(psm,128,1,0,0,3);
        palette[3]=0x801f;
        decode(t);
        assert(pixels.front()==0x880000f8);
    }

    // Region repeat can address a different page. Register padding after
    // the last live mip cannot change identity, even with zero stride.
    const auto repeat=layout(texture(PSMCT32,1024),3|(3ull<<4)|(64ull<<14));
    const auto old=get(repeat);
    memory.write_pixel(PSMCT32,1024,1,67,0,0x01010203);
    assert(decode(repeat)!=old && pixels[3]==0x02010203);
    const auto region=layout(texture(PSMCT32,1024),2|(67ull<<4)|(67ull<<14));
    decode(region);
    assert(pixels.front()==pixels[3] && pixels.front()==0x02010203);
    auto mip=LocalTexture{base.binding,0,4096,0,1};
    const auto chain=get(mip);
    assert(get({base.binding,0,4096|(63ull<<20),42,1})==chain);
    memory.write_pixel(PSMCT32,4096,0,0,0,0x02001122);
    assert(decode(mip)!=chain && pixels[4096]==0x04001122 && pixels.size()==4096+1024);
    assert(cache.stats().verifiedLevels==cache.stats().cleanLevels+cache.stats().exactLevels);

    for(const auto psm:{PSMCT16,PSMCT16S,PSMCT24,PSMCT32}) {
        const auto t=layout(texture(psm,2000),0,0x8000008000ull|0x40);
        const std::uint32_t src[]={0xff112233,0x00000000};
        write_color_rectangle(memory,psm,2000,1,1,2,2,1,src);
        decode(t);
        assert(pixels[9]==(psm==PSMCT24?0x80112233u:psm==PSMCT32?0xff112233u:0xff102030u));
        assert(pixels[10]==0);
        std::array<std::uint32_t,20> view{};
        read_scanout(memory,psm,2000,1,4,4,view,5);
        assert(view[11]==(0xff000000|memory.read_pixel(psm,2000,1,1,2)) && view[14]==0);
    }
    const auto last=get(base);
    cache.advance(3);
    assert(get(base,4)==last);
    cache.advance(7);
    const auto fresh=get(base,8);
    assert(fresh!=last);
    LocalTextureCache<int> restored(std::move(cache));
    cache=std::move(restored);
    assert(get(base,9)==fresh);
    cache=LocalTextureCache<int>{};
    assert(get(base,10)!=fresh && fresh->source.size()==16384);
}
