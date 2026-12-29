#pragma once
#include "native_atlas_pixels.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <utility>

namespace ps2::renderer::gpu::hw::native_image {

struct AtlasTile {
    TextureLease source;
    AtlasCell cell{};
    AtlasFill fill{};
};
// Row-major, with the tile being extended at index 4.
using AtlasGrid=std::array<const AtlasTile *,9>;

namespace atlas_detail {
inline AtlasEdge shared_edge(const AtlasTile &self,const AtlasTile &peer,unsigned side,bool backgrounds) {
    const auto &a=self.cell,&b=peer.cell;
    const bool horizontal=side==1 || side==7;
    const unsigned axis=horizontal ? 0 : 1;
    const unsigned length=1+std::min(a[axis+2]-a[axis],b[axis+2]-b[axis]);
    AtlasEdge edge;
    // Continuous indexed backgrounds admit gradients. Even there the
    // shorter cell bounds all reads along the shared side.
    if(backgrounds)return edge.set()>>(edge.size()-length);
    for(unsigned i=0;i<length;++i) {
        const auto first=horizontal ? color(self.source,a[0]+i,side==1 ? a[1] : a[3])
                                    : color(self.source,side==3 ? a[0] : a[2],a[1]+i);
        const auto second=horizontal ? color(peer.source,b[0]+i,side==1 ? b[3] : b[1])
                                     : color(peer.source,side==3 ? b[2] : b[0],b[1]+i);
        if((first>>24)==128 && (second>>24)==128)edge.set(i);
    }
    // A single opaque contact cannot prove a complete 2x2 filter footprint.
    return edge & ((edge<<1) | (edge>>1));
}
} // namespace atlas_detail

inline TextureLease atlas_extend(const AtlasGrid &neighbors) {
    if(!neighbors[4])return {};
    std::array<bool,9> background{};
    for(unsigned i=0;i<neighbors.size();++i)if(const auto *tile=neighbors[i]) {
        if((tile->fill!=AtlasFill::rectangle && tile->fill!=AtlasFill::contour) ||
           !atlas_cell(tile->source,tile->cell))return {};
        background[i]=atlas_background(tile->source,tile->cell,tile->fill);
    }
    const auto &self=*neighbors[4];
    std::array<AtlasEdge,9> edges{};
    bool joined=false;
    for(unsigned side:{1u,3u,5u,7u})if(const auto *peer=neighbors[side]) {
        edges[side]=atlas_detail::shared_edge(self,*peer,side,background[4] && background[side]);
        joined|=edges[side].any();
    }
    if(!joined)return {};

    const auto [left,top,right,bottom]=self.cell;
    const auto w=unsigned(right-left+1),h=unsigned(bottom-top+1),stride=w+2;
    auto pixels=std::make_shared<ImagePixels>();
    pixels->revision=publication_revision();
    pixels->samples.resize(stride*(h+2));
    auto *out=pixels->samples.data();
    for(unsigned y=0;y<h;++y)
        atlas_detail::copy_row(self.source,left,top+y,w,out+(y+1)*stride+1);

    // Take the layer's clamped texel from the decoded interior. A donor
    // supplies RGB only; coverage and depth tests use the original alpha.
    const auto border=[&](unsigned x,unsigned y) {
        const auto sx=std::clamp(x,1u,w)-1,sy=std::clamp(y,1u,h)-1;
        const auto col=x==0 ? 0u : x>w ? 2u : 1u,row=y==0 ? 0u : y>h ? 2u : 1u;
        auto value=out[(sy+1)*stride+sx+1];
        const auto px=edges[3+col][sy] ? col : 1u;
        auto py=edges[row*3+1][sx] ? row : 1u;
        // A missing diagonal with two approved sides uses the left/right tile.
        if(px!=1 && py!=1 && !neighbors[py*3+px])py=1;
        const auto slot=py*3+px;
        const auto *peer=neighbors[slot];
        if(peer && peer!=&self && (value>>24)) {
            const auto &cell=peer->cell;
            const auto tx=px==1 ? cell[0]+sx : px==0 ? cell[2] : cell[0];
            const auto ty=py==1 ? cell[1]+sy : py==0 ? cell[3] : cell[1];
            const auto adjacent=atlas_detail::color(peer->source,tx,ty);
            if((adjacent>>24) && ((background[4] && background[slot]) ||
               ((value>>24)==128 && (adjacent>>24)==128)))
                value=(value&0xff000000u)|(adjacent&0xffffffu);
        }
        out[y*stride+x]=value;
    };
    for(unsigned x=0;x<stride;++x) {border(x,0);border(x,h+1);}
    for(unsigned y=1;y<=h;++y) {border(0,y);border(w+1,y);}
    return atlas_direct(std::move(pixels),stride,h+2);
}

} // namespace ps2::renderer::gpu::hw::native_image
