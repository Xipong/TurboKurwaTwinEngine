#pragma once
#include "native_image_binding.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>

namespace ps2::renderer::gpu::hw::native_image {

using AtlasCell=std::array<int,4>; // inclusive left, top, right, bottom
using AtlasOffset=std::array<int,2>;
using AtlasEdge=std::bitset<512>;
struct AtlasRect {
    float left,top,right,bottom;
};
enum class AtlasFill {pending,none,rectangle,contour};

inline bool atlas_source(const TextureLease &t) {
    if(!t || t->levels!=1 || t->palette_format || !t->palette || !t->palette->revision ||
       t->width<2 || t->height<2 || t->width>AtlasEdge{}.size() || t->height>AtlasEdge{}.size())return false;
    const auto &image=t->images[0];
    return image && image->revision && image->pixels && image->pixels->revision &&
           (image->format==0x13 || image->format==0x14) &&
           image->width==t->width && image->height==t->height && image->complete();
}

inline bool atlas_cell(const TextureLease &t,const AtlasCell &cell) {
    const auto [left,top,right,bottom]=cell;
    return atlas_source(t) && left>=0 && top>=0 && left<right && top<bottom &&
           unsigned(right)<t->width && unsigned(bottom)<t->height;
}

namespace atlas_detail {

// Callers validate the source and range once before processing a row or cell.
// P4 packing continues through row boundaries, including odd-width images.
template<bool four>
inline unsigned index(const std::uint8_t *packed,unsigned i) {
    if constexpr(four)return (packed[i/2]>>(4*(i&1)))&15u;
    return packed[i];
}

inline std::uint32_t color(const TextureLease &t,unsigned x,unsigned y) {
    const auto &image=*t->images[0];
    const auto *packed=image.pixels->packed.data();
    const auto i=y*t->width+x;
    return t->palette->entries[image.format==0x13 ? index<false>(packed,i) : index<true>(packed,i)];
}

inline void copy_row(const TextureLease &source,unsigned x,unsigned y,unsigned count,std::uint32_t *out) {
    const auto &image=*source->images[0];
    const auto *packed=image.pixels->packed.data();
    const auto *colors=source->palette->entries.data();
    const auto first=y*source->width+x;
    if(image.format==0x13) {
        for(unsigned i=0;i<count;++i)out[i]=colors[packed[first+i]];
    } else {
        for(unsigned i=0;i<count;++i)out[i]=colors[index<true>(packed,first+i)];
    }
}

} // namespace atlas_detail

inline std::uint32_t atlas_color(const TextureLease &t,unsigned x,unsigned y) {
    if(!atlas_source(t) || x>=t->width || y>=t->height)return 0;
    return atlas_detail::color(t,x,y);
}

inline TextureLease atlas_direct(std::shared_ptr<ImagePixels> pixels,unsigned w,unsigned h) {
    // The decoded view includes at most one extra texel on each side.
    if(!pixels || !pixels->revision || !w || !h || w>AtlasEdge{}.size()+2 || h>AtlasEdge{}.size()+2 ||
       pixels->samples.size()!=w*h)return {};
    auto texture=std::make_shared<Texture>();
    texture->width=w;
    texture->height=h;
    texture->images[0]=std::make_shared<Image>(Image{pixels->revision,w,h,0,std::move(pixels)});
    return texture;
}

inline AtlasFill atlas_classify(const TextureLease &t,const AtlasCell &cell) {
    if(!atlas_cell(t,cell))return AtlasFill::none;
    const auto &image=*t->images[0];
    const auto &palette=*t->palette;
    const auto [left,top,right,bottom]=cell;
    const auto *packed=image.pixels->packed.data();
    // An unknown color has the same rejection rule as signed alpha, but
    // unused holes in a sparse palette must not disqualify the cell.
    std::array<std::uint8_t,256> alpha;
    const unsigned colors=image.format==0x13 ? 256u : 16u;
    for(unsigned i=0;i<colors;++i)
        alpha[i]=palette.valid[i] ? std::uint8_t(palette.entries[i]>>24) : std::uint8_t{255};

    // A filled rectangle may end with a clear suffix on the right or bottom.
    // Contours require an opaque border sample before testing local joints.
    const auto scan=[&]<bool four>() {
        unsigned width=0;
        bool ended=false,rectangle=true,opaque=false;
        for(int y=top;y<=bottom;++y) {
            unsigned filled=0;
            const auto row=y*t->width;
            for(int x=left;x<=right;++x) {
                const auto a=alpha[atlas_detail::index<four>(packed,row+x)];
                if(a>128)return AtlasFill::none;
                if(a && filled++!=unsigned(x-left))rectangle=false;
                if(a==128 && (x==left || x==right || y==top || y==bottom))opaque=true;
            }
            if(y==top)width=filled;
            if(!filled)ended=true;
            else if(ended || filled!=width)rectangle=false;
        }
        if(rectangle && width)return AtlasFill::rectangle;
        return opaque?AtlasFill::contour:AtlasFill::none;
    };
    return image.format==0x13 ? scan.template operator()<false>() : scan.template operator()<true>();
}

inline bool atlas_full(const TextureLease &t,const AtlasCell &cell) {
    return t && cell[0]==0 && cell[1]==0 && cell[2]>=0 && cell[3]>=0 &&
           unsigned(cell[2])+1==t->width && unsigned(cell[3])+1==t->height;
}

inline bool atlas_background(const TextureLease &t,const AtlasCell &cell,AtlasFill fill) {
    return fill==AtlasFill::rectangle && atlas_source(t) && t->images[0]->format==0x13 && atlas_full(t,cell);
}

inline int atlas_side(float a,float b,unsigned samples,float c,float d,unsigned peer_samples,bool partial) {
    if(!samples || !peer_samples)return -1;
    const double pitch=(double(b)-a)/samples,other=(double(d)-c)/peer_samples;
    if(!std::isfinite(pitch) || !std::isfinite(other) || pitch<=0 || other<=0 ||
       std::abs(pitch-other)>std::min(pitch,other)*1.e-5)return -1;
    // Origin and extent may be scaled separately. Allow roundoff well below
    // a single 12.4 UV step, and partial overlap only for coincident starts.
    const double tolerance=std::min(pitch,other)/1024.;
    if(std::abs(double(a)-c)<=tolerance) {
        if(samples==peer_samples && std::abs(double(b)-d)<=tolerance)return 1;
        return partial && samples!=peer_samples ? 1 : -1;
    }
    if(std::abs(double(a)-d)<=tolerance)return 0;
    if(std::abs(double(b)-c)<=tolerance)return 2;
    return -1;
}

} // namespace ps2::renderer::gpu::hw::native_image
