#include "native_image_resources.hpp"
#include <cassert>

namespace image=ps2::renderer::gpu::hw::native_image;
using image::TextureRect;
using Pixels=std::vector<std::uint32_t>;

static void grids() {
    constexpr TextureRect chart{0,0,16,8};
    const auto fractional=image::exact_crop(chart,{3,1,2,2},20,12);
    assert((fractional && fractional->source==TextureRect{0,0,8,4} && fractional->pixels==TextureRect{0,0,10,6}));
    const auto corner=image::exact_crop(chart,{15,7,1,1},20,12);
    assert((corner && corner->source==TextureRect{12,6,4,2} && corner->pixels==TextureRect{15,9,5,3}));
    const auto integer=image::exact_crop({4,2,8,4},{5,3,2,1},64,32);
    assert((integer && integer->source==TextureRect{5,3,2,1} && integer->pixels==TextureRect{8,8,16,8}));
    const auto reduced=image::exact_crop({7,8,8,4},{10,9,1,1},4,2);
    assert((reduced && reduced->source==TextureRect{9,8,2,2} && reduced->pixels==TextureRect{1,0,1,1}));
    assert(!image::exact_crop({4,2,8,4},{3,2,2,1},64,32));
    assert(!image::exact_crop(chart,{15,7,2,1},20,12));
    assert(!image::exact_crop(chart,{1,2,UINT32_MAX,1},20,12));
    assert(!image::exact_crop(chart,{3,1,0,2},20,12));
    assert(!image::exact_crop(chart,chart,0,12));
    const auto huge=image::exact_crop({0,0,UINT32_MAX,1},{UINT32_MAX-1,0,1,1},2,1);
    assert(huge && huge->source.width==UINT32_MAX && huge->pixels.width==2);
}

static void direct() {
    const auto words=image::capture_level({4,3,0},[](unsigned x,unsigned y){return 0x81000000u+y*4+x;});
    assert(image::decode(words,nullptr,0,false,{1,1,2,2})==Pixels({0x81000005,0x81000006,0x81000009,0x8100000a}));
    assert(image::decode(words,nullptr,0,false,{0,2,4,1})==Pixels({0x81000008,0x81000009,0x8100000a,0x8100000b}));
    assert(!image::decode(words,nullptr,0,false,{2,0,UINT32_MAX,1}));
    assert(!image::decode(words,nullptr,0,false,{0,3,1,1}));
    constexpr std::uint64_t texa=(0xa1ull<<32)|0x55;
    const auto rgb=image::capture_level({4,3,1},[](unsigned x,unsigned y){return x==1 ? 0u : (y<<16)+x;});
    assert(image::decode(rgb,nullptr,texa,true,{1,1,2,2})==Pixels({0,0x55010002,0,0x55020002}));
    const auto rgb5=image::capture_level({4,3,2},[](unsigned x,unsigned y){return (x<<5)|((y&1u)<<15);});
    assert(image::decode(rgb5,nullptr,texa,true,{1,1,2,2})==Pixels({0xa1000800,0xa1001000,0x55000800,0x55001000}));
}

static void indexed() {
    image::Palette sparse;
    sparse.valid.set(3).set(4);
    sparse.entries[3]=0x801f;
    sparse.entries[4]=0;
    const auto indices=image::capture_level({5,2,0x14},[](unsigned x,unsigned){return x+1;});
    const auto crop=image::decode(indices,&sparse,0x8000000040ull,true,{2,1,2,1},2);
    assert(crop==Pixels({0x800000f8,0}));
    assert(!image::decode(indices,&sparse,0,true,{1,1,3,1},2));
    // Force the large, fully populated CLUT path. Odd source pitch alternates
    // between low and high nibble row starts for T4; T8 uses a byte stride.
    image::Palette full;
    full.valid.set();
    for (unsigned i=0;i<256;++i) full.entries[i]=0x80000000u+i;
    for (const auto format:{0x14u,0x13u}) {
        const auto mask=format==0x14 ? 15u : 255u;
        const auto atlas=image::capture_level({23,21,format},[&](unsigned x,unsigned y){return (x+31*y)&mask;});
        const auto rgba=image::decode(atlas,&full,0,false,{2,1,19,18});
        assert(rgba && rgba->size()==19*18);
        for (unsigned y=0;y<18;++y) for (unsigned x=0;x<19;++x)
            assert((*rgba)[19*y+x]==0x80000000u+((x+2+31*(y+1))&mask));
    }
}

int main() {
    grids();
    direct();
    indexed();
}
