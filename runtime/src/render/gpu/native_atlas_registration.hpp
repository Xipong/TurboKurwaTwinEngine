#pragma once

#include "native_atlas_pixels.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace ps2::renderer::gpu::hw::native_image {

// Register a cropped foreground against a background sampled on an
// independently rounded grid. Only exact opaque colors can establish a shift.
class AtlasRegistration {
public:
    struct Result {
        std::optional<AtlasOffset> shift;
        TextureLease view;
    };

private:
    struct Pair {
        std::array<std::uint64_t,4> revisions;
        std::array<unsigned,4> dimensions;
        AtlasCell cell;
        AtlasOffset origin,limit;
        bool operator==(const Pair &) const = default;
    };
    struct Match {
        Pair pair;
        Result result;
    };
    std::vector<Match> matches_;

    static std::optional<AtlasOffset> register_cell(const TextureLease &front,const TextureLease &back,
                                                     const Pair &pair) {
        const auto [left,top,right,bottom]=pair.cell;
        // A mask can straddle two panels. Only the panel covering most of
        // its silhouette can establish a match, and only its own samples
        // can vote. Flat colors and ambiguous translations prove nothing.
        std::array<unsigned,9> hits{},overlap{};
        unsigned opaque=0;
        // Count distinct matched colors per translation. Multiple CLUT
        // entries can name one color, and unrelated pixels cannot vote.
        std::array<std::array<unsigned,4>,9> colors{};
        std::array<unsigned,9> distinct{};
        for(int y=top;y<=bottom;++y)for(int x=left;x<=right;++x) {
            const auto index=front->images[0]->sample(y*front->width+x);
            const auto rgba=front->palette->entries[index];
            if(!front->palette->valid.test(index) || (rgba>>24)>128)return {};
            if((rgba>>24)!=128)continue;
            ++opaque;
            for(int j=pair.origin[1];j<=pair.limit[1];++j) {
                const unsigned v=y+j;
                if(v>=back->height)continue;
                for(int i=pair.origin[0];i<=pair.limit[0];++i) {
                    const unsigned u=x+i;
                    if(u>=back->width)continue;
                    const auto k=(j-pair.origin[1])*3+i-pair.origin[0];
                    ++overlap[k];
                    if(atlas_detail::color(back,u,v)!=rgba)continue;
                    ++hits[k];
                    auto &n=distinct[k];
                    auto &values=colors[k];
                    if(n<values.size() && std::ranges::find(values,rgba)==values.end())
                        values[n++]=rgba;
                }
            }
        }
        const auto best=std::ranges::max_element(hits);
        const auto i=int(best-hits.begin());
        const auto covered=overlap[i];
        if(distinct[i]<4 || *best<16 || covered<=opaque/2 || *best*3<=covered*2)return {};
        *best=0;
        if(std::ranges::max(hits)>covered/2)return {};
        return AtlasOffset{pair.origin[0]+i%3,pair.origin[1]+i/3};
    }

    // A painted strip can extend one texel beyond any side of a cutout.
    // Require a clear separator from the next cell. At the texture boundary
    // there is no separator to inspect. Require a majority of exact matches
    // to the registered painting, with better support than repeating the rim.
    static TextureLease guard_view(const TextureLease &t,const TextureLease &back,
                                   const AtlasCell &cell,AtlasOffset shift) {
        const auto [left,top,right,bottom]=cell;
        const unsigned w=right-left+3,h=bottom-top+3;
        std::array<AtlasEdge,4> edges{}; // left, top, right, bottom
        for(int side=0;side<4;++side) {
            const int axis=side%2,along=1-axis,step=side<2?-1:1;
            const auto extent=axis?t->height:t->width;
            const int inside=cell[side],outside=inside+step;
            if(unsigned(outside)>=extent)continue;
            const bool boundary=unsigned(outside+step)>=extent;
            auto &edge=edges[side];
            AtlasEdge covered,hits,repeated;
            for(int i=cell[along];i<=cell[along+2];++i) {
                const auto sample=[&](int n) {
                    const auto index=t->images[0]->sample(axis?n*t->width+i:i*t->width+n);
                    return t->palette->valid.test(index) ? t->palette->entries[index] : 0xffffffffu;
                };
                if(!boundary && (sample(outside+step)>>24)!=0){edge.reset();break;}
                const auto guard=sample(outside);
                if((sample(inside)>>24)!=128 || (guard>>24)!=128)continue;
                if(boundary) {
                    const unsigned x=(axis?i:outside)+shift[0],y=(axis?outside:i)+shift[1];
                    if(x<back->width && y<back->height) {
                        const auto rgba=atlas_detail::color(back,x,y);
                        covered.set(i);
                        hits.set(i,rgba==guard);
                        repeated.set(i,rgba==sample(inside));
                    }
                }
                edge.set(i);
            }
            edge&=(edge<<1)|(edge>>1);
            if(boundary) {
                const auto overlap=(covered&edge).count(),same=(hits&edge).count();
                if(overlap*2<=edge.count() || same<8 || same*2<=overlap || same<=(repeated&edge).count())
                    edge.reset();
            }
        }
        if(std::ranges::none_of(edges,[](const AtlasEdge &edge){return edge.any();}))return {};
        auto pixels=std::make_shared<ImagePixels>();
        pixels->revision=publication_revision();
        pixels->samples.resize(w*h);
        for(unsigned v=0;v<h;++v)for(unsigned u=0;u<w;++u) {
            auto y=std::clamp(top+int(v)-1,top,bottom);
            auto x=std::clamp(left+int(u)-1,left,right);
            // A corner cannot prove a diagonal neighbor. Extend only
            // one validated edge there and preserve the original alpha.
            if(!u && edges[0][y])--x;
            else if(u+1==w && edges[2][y])++x;
            else if(!v && edges[1][x])--y;
            else if(v+1==h && edges[3][x])++y;
            pixels->samples[v*w+u]=atlas_detail::color(t,x,y);
        }
        return atlas_direct(std::move(pixels),w,h);
    }

public:
    Result evaluate(const TextureLease &front,const TextureLease &back,const AtlasCell &cell,
                    AtlasOffset origin,AtlasOffset limit) {
        if(!atlas_cell(front,cell) || !atlas_source(back) ||
           front->images[0]->format!=gs::PSMT8 || back->images[0]->format!=gs::PSMT8)return {};
        // The inclusive search window has at most three shifts per axis.
        // Requiring possible overlap also bounds signed coordinate arithmetic.
        for(unsigned axis=0;axis<2;++axis) {
            const int extent=int(axis ? back->height : back->width);
            if(origin[axis]>limit[axis] || std::int64_t(limit[axis])-origin[axis]>2 ||
               limit[axis]<-cell[axis+2] || origin[axis]>=extent-cell[axis])return {};
        }
        // Logical aliases share immutable pixels. atlas_source rejects
        // unversioned inputs before they can enter the cache.
        const Pair key{{front->images[0]->pixels->revision,front->palette->revision,
                        back->images[0]->pixels->revision,back->palette->revision},
                       {front->width,front->height,back->width,back->height},cell,origin,limit};
        const auto match=std::ranges::find(matches_,key,&Match::pair);
        if(match!=matches_.end())return match->result;
        if(matches_.size()==128)matches_.erase(matches_.begin());
        const auto shift=register_cell(front,back,key);
        matches_.push_back({key,{shift,shift?guard_view(front,back,cell,*shift):TextureLease{}}});
        return matches_.back().result;
    }

    struct Alignment {
        std::array<float,2> correction;
        TextureLease view;
    };

    // Displacement is expressed in the common plane of the two rectangles.
    // The overlap determines a small integral window in texture coordinates.
    std::optional<Alignment> align(const TextureLease &front,const TextureLease &back,
            const AtlasCell &cell,AtlasRect background,std::array<float,2> size,
            std::array<double,2> displacement) {
        if(!atlas_cell(front,cell) || !atlas_source(back))return {};
        const std::array pitch{(background.right-background.left)/back->width,
                               (background.bottom-background.top)/back->height};
        std::array<float,2> delta{};
        AtlasOffset origin{},limit{};
        for(unsigned axis=0;axis<2;++axis) {
            const auto length=size[axis];
            const auto span=pitch[axis]*(cell[axis+2]+1-cell[axis]);
            if(!(length>0 && pitch[axis]>0 && std::isfinite(length) &&
                 std::abs(length-span)<=length*1.e-5f))return {};
            const double phase=displacement[axis]/pitch[axis]-cell[axis];
            if(!(phase+(cell[axis+2]+1)>0 && phase+cell[axis]<(axis?back->height:back->width)))return {};
            // Permit fractional camera roundoff on either side of an integer.
            constexpr double radius=1.001;
            origin[axis]=int(std::ceil(phase-radius));
            limit[axis]=int(std::floor(phase+radius));
            delta[axis]=float(phase);
        }
        auto match=evaluate(front,back,cell,origin,limit);
        if(!match.shift)return {};
        for(unsigned i=0;i<2;++i)delta[i]=((*match.shift)[i]-delta[i])*pitch[i];
        return Alignment{delta,std::move(match.view)};
    }
};

} // namespace ps2::renderer::gpu::hw::native_image
