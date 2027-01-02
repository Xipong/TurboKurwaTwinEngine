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
    LocalTextureCache<int> cache(memory,true);
    int selected=0;
    const auto get=[&](const LocalTexture &t,unsigned epoch=1) {
        return cache.acquire(t,palette,epoch,[&](const auto &,auto) { return ++selected; });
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

    // Select the upper half of the 16-bit CLUT. Only the addressed
    // palette can invalidate a revision, even when VRAM did not change.
    for(const auto cpsm:{PSMCT16,PSMCT16S}) for(const auto psm:{PSMT4,PSMT4HL,PSMT4HH,PSMT8,PSMT8H}) {
        const auto word=texture(psm,256)|(std::uint64_t(cpsm)<<51);
        const auto lower=layout(word,0,0x44ull<<32),upper=layout(word|(16ull<<56),0,0x44ull<<32);
        memory.write_pixel(psm,256,1,0,0,3);
        palette[3]=0x801f;
        palette[259]=0x83e0;
        const auto low=decode(lower);
        assert(pixels.front()==0x880000f8);
        const auto highBank=decode(upper);
        assert(pixels.front()==0x8800f800 && highBank->palette[3]==0x83e0);
        palette[259]=0xfc00;
        assert(get(lower)==low && decode(upper)!=highBank && pixels.front()==0x88f80000);
    }

    // CT32 I8 saturates the bank number while preserving the low nibble.
    const auto shifted=layout(texture(PSMT8,384)|(2ull<<56));
    for(unsigned i=0;i<256;++i)palette[i]=0x80000000u+i;
    for(unsigned i=0;i<4;++i)memory.write_pixel(PSMT8,384,1,i,0,i==0?0:223+(i-1)*16);
    const auto limited=decode(shifted);
    assert(pixels[0]==0xff000020 && pixels[1]==0xff0000ff && pixels[2]==pixels[1] && pixels[3]==pixels[1]);
    palette[31]=0;
    assert(get(shifted)==limited);
    palette[255]=0;
    assert(decode(shifted)!=limited && !pixels[1] && !pixels[2] && !pixels[3]);

    // Region repeat can address a different page. Register padding after
    // the last live mip cannot change identity, even with zero stride.
    const auto repeat=layout(texture(PSMCT32,1024),3|(3ull<<4)|(64ull<<14));
    const auto old=get(repeat);
    memory.write_pixel(PSMCT32,1024,1,67,0,0x01010203);
    assert(decode(repeat)!=old && pixels[3]==0x02010203);
    // The mask and offset are baked into the uploaded chart, not its
    // sampler. A tap just beyond the last texel must reach the first.
    for(unsigned u=0;u<4;++u)for(unsigned v=0;v<4;++v) {
        const auto axis=layout(texture(PSMCT32,1024),u|(v<<2)|(3ull<<4)|(3ull<<24));
        assert(axis.binding.repeat()==unsigned(u==0 || u==3)+2u*unsigned(v==0 || v==3));
    }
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
        assert(view[11]==(psm==PSMCT16 || psm==PSMCT16S ? 0xff102030u : 0xff112233u));
        assert(view[12]==0xff000000 && view[14]==0);
        if(psm==PSMCT16 || psm==PSMCT16S) {
            memory.write_pixel(psm,2000,1,0,0,0x001f);
            memory.write_pixel(psm,2000,1,1,0,0x83e0);
            memory.write_pixel(psm,2000,1,2,0,0x7c00);
            read_scanout(memory,psm,2000,1,3,1,view,3);
            assert(view[0]==0xff0000f8 && view[1]==0xff00f800 && view[2]==0xfff80000);
        }
    }
    // A copy back from temporary storage must update the resident target
    // before an overlay, without replacing the untouched color or alpha.
    struct Move { std::uint64_t bitbltbuf,trxpos,trxreg,trxdir; };
    Move move{(1ull<<16)|(1ull<<48)|(3800ull<<32), (1ull<<32)|(2ull<<48), 2|(1ull<<32),2};
    memory.write_pixel(PSMCT32,0,1,0,0,0x40112233);
    memory.write_pixel(PSMCT32,0,1,1,0,0x80445566);
    gs::Transfer cursor;
    memory.begin(cursor,move,[]{},[]{});
    const auto patch=local_color_update(memory,move,64,8,128,12);
    assert(patch.x==2 && patch.y==3 && patch.width==4 && patch.height==1);
    assert((patch.rgba==std::vector<std::uint32_t>{0x80112233,0x80112233,0xff445566,0xff445566}));
    move.bitbltbuf|=std::uint64_t(PSMZ32)<<56;
    assert(local_color_update(memory,move,64,8,128,12).rgba.empty());
    // Discard draw-only fields and unused clamp values. A changed TCC or
    // relevant alpha value must still select a new upload.
    const auto color=texture(PSMCT32,3400);
    const auto slot=get(layout(color));
    assert(get(layout(color|(7ull<<35)|(31ull<<55),0x1ffull<<14,0xff))==slot);
    assert(get(layout(color^(1ull<<34)))!=slot);
    const auto indexed16=texture(PSMT4,3410)|(2ull<<51);
    const auto narrow=get(layout(indexed16,0,0x42));
    assert(get(layout(indexed16|(7ull<<61)|(3ull<<35),0,0x42))==narrow);
    assert(get(layout(indexed16,0,0x43))!=narrow);
    // One chart can alternate between palettes loaded from two different
    // addresses. Retain both immutable publications across A/B/A draws.
    const auto original=palette[3];
    palette[3]^=0x7fffu;
    assert(get(layout(indexed16|(31ull<<37),0,0x42))!=narrow);
    palette[3]=original;
    assert(get(layout(indexed16,0,0x42))==narrow);
    palette[3]^=1u;
    assert(get(layout(indexed16,0,0x42))!=narrow);

    // High atlas crop starts beyond the physical wrap, then fits one page.
    const auto chart=layout(texture(PSMCT32,16383,6,9),8|(384ull<<24)|(415ull<<34));
    const auto crop=get(chart);
    assert(crop->source.size()==8192);
    memory.write_pixel(PSMCT32,16383,1,1,1,0);
    assert(get(chart)==crop);
    memory.write_pixel(PSMCT32,16383,1,1,384,0x80112233u);
    assert(decode(chart)!=crop && pixels[1]==0xff112233);

    // A six-level chain crosses MIPTBP registers. Mip 4 shares the physical
    // page of mip 3, at a distinct block, and still owns a separate offset.
    const auto chain_base=layout(texture(PSMCT32,5000,6,6));
    const auto m1=6000ull|(7000ull<<20)|(8000ull<<40);
    const auto m2=8001ull|(9000ull<<20)|(10000ull<<40);
    const LocalTexture deep{chain_base.binding,0,m1,m2,6};
    const auto all=get(deep);
    const LocalTexture short_chain{chain_base.binding,0,m1,m2,4};
    const auto four=get(short_chain);
    assert(four==get({chain_base.binding,0,m1,m2^(1ull<<20),4}));
    assert(four!=get({chain_base.binding,0,m1,m2+1,4}));
    assert(all!=get({chain_base.binding,0,m1,m2^(1ull<<40),6}));
    memory.write_pixel(PSMCT32,8001,0,0,0,0x80000007);
    assert(decode(deep)!=all && pixels[4096+1024+256+64]==0xff000007);
    assert(pixels.size()==4096+1024+256+64+16+4+1);
    const auto last=get(base);
    cache.advance(3);
    assert(get(base,4)==last);
    cache.advance(7);
    const auto fresh=get(base,8);
    assert(fresh!=last);
    LocalTextureCache<int> restored(std::move(cache));
    cache=std::move(restored);
    assert(get(base,9)==fresh);
    cache=LocalTextureCache<int>{memory};
    assert(get(base,10)!=fresh && fresh->source.size()==16384);
}
