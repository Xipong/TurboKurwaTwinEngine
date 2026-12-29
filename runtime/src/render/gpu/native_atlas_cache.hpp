#pragma once
#include "native_atlas_apron.hpp"
#include <deque>

namespace ps2::renderer::gpu::hw::native_image {

// Decoding and seam coverage depend on immutable samples. Placement, lifetime
// and permission to use a neighbour are checked by the scene on every draw.
// Keep neither the source texture leases nor their publication receipts here.
class AtlasCache {
    struct Stamp {
        std::uint64_t image{},palette{};
        AtlasCell cell{};
        unsigned width{},height{},format{};
        AtlasFill fill{};
        bool operator==(const Stamp &) const =default;
    };
    static Stamp stamp(const TextureLease &source,const AtlasCell &cell,AtlasFill fill={}) {
        const auto &image=*source->images[0];
        return {image.pixels->revision,source->palette->revision,cell,
                image.width,image.height,image.format,fill};
    }
    struct Coverage {
        Stamp key;
        AtlasFill fill;
        std::shared_ptr<const Palette> colors;
    };
    using Signature=std::array<Stamp,9>;
    struct Apron {
        Signature key;
        TextureLease view;
        std::size_t bytes;
    };
    std::deque<Coverage> coverage_;
    std::deque<Apron> aprons_;
    std::size_t bytes_{};
    static constexpr std::size_t byte_limit=16u<<20;

public:
    AtlasFill classify(const TextureLease &source,const AtlasCell &cell) {
        if(!atlas_cell(source,cell))return AtlasFill::none;
        const auto key=stamp(source,cell);
        const auto hit=std::ranges::find(coverage_,key,&Coverage::key);
        if(hit!=coverage_.end())return hit->fill;
        const auto fill=atlas_classify(source,cell);
        if(coverage_.size()==512)coverage_.pop_front();
        // Preserve the interned colors across uploads, without keeping the
        // live publication alive. A different palette has its own revision.
        coverage_.push_back({key,fill,source->palette->contents.lock()});
        return fill;
    }

    AtlasTile tile(const TextureLease &source,const AtlasCell &cell) {
        if(!atlas_cell(source,cell))return {};
        return {source,cell,atlas_full(source,cell) ? classify(source,cell) : AtlasFill::pending};
    }

    TextureLease extend(const AtlasGrid &grid) {
        if(!grid[4])return {};
        Signature key{};
        for(unsigned i=0;i<grid.size();++i)if(const auto *tile=grid[i]) {
            if(!atlas_cell(tile->source,tile->cell))return {};
            // Compare the centre first. All eight donors, including missing
            // corners, participate in equality even for rejected contours.
            key[(i+5)%9]=stamp(tile->source,tile->cell,tile->fill);
        }
        const auto hit=std::ranges::find(aprons_,key,&Apron::key);
        if(hit!=aprons_.end())return hit->view;
        auto view=atlas_extend(grid);
        const auto bytes=view ? view->images[0]->pixels->samples.capacity()*sizeof(std::uint32_t) : 0;
        if(bytes>byte_limit)return view;
        while(aprons_.size()>=256 || bytes_+bytes>byte_limit) {
            bytes_-=aprons_.front().bytes;
            aprons_.pop_front();
        }
        aprons_.push_back({key,view,bytes});
        bytes_+=bytes;
        return view;
    }
};

// The caller selects comparable surfaces in one coordinate system. Resolve
// conflicting contacts before deriving an image, using only admitted tiles.
class AtlasNeighbors {
    AtlasCache &cache_;
    AtlasTile &center_;
    AtlasRect area_;
    AtlasGrid grid_{};
    std::bitset<9> blocked_{};

    bool ready(AtlasTile &tile) {
        if(tile.fill==AtlasFill::pending)tile.fill=cache_.classify(tile.source,tile.cell);
        return tile.fill!=AtlasFill::none;
    }
public:
    AtlasNeighbors(AtlasCache &cache,AtlasTile &center,AtlasRect area)
        :cache_(cache),center_(center),area_(area) {
        grid_[4]=&center;
    }

    // References to accepted neighbours must remain valid through resolve().
    // A competing centre prevents every join. Other conflicts affect one edge.
    bool consider(AtlasTile &tile,AtlasRect q) {
        if(!atlas_cell(center_.source,center_.cell) || center_.fill==AtlasFill::none)return false;
        if(!atlas_cell(tile.source,tile.cell) || tile.fill==AtlasFill::none)return true;
        const auto &p=area_;
        const auto &a=center_.cell,&b=tile.cell;
        const bool partial=!atlas_full(center_.source,a) || !atlas_full(tile.source,b);
        const int col=atlas_side(p.left,p.right,a[2]-a[0]+1,q.left,q.right,b[2]-b[0]+1,partial);
        const int row=atlas_side(p.top,p.bottom,a[3]-a[1]+1,q.top,q.bottom,b[3]-b[1]+1,partial);
        if(col<0 || row<0) {
            if(partial) {
                if((col==0 || col==2) && p.top<q.bottom && q.top<p.bottom)blocked_.set(3+col);
                if((row==0 || row==2) && p.left<q.right && q.left<p.right)blocked_.set(3*row+1);
            }
            return true;
        }
        // Most packed sprites have no adjacent tile. Delay the alpha scan
        // until there is geometric support on both axes.
        if(!ready(center_))return false;
        if(!ready(tile))return true;
        const auto slot=unsigned(3*row+col);
        if(grid_[slot])blocked_.set(slot);
        else grid_[slot]=&tile;
        return slot!=4;
    }

    TextureLease resolve() const {
        auto grid=grid_;
        for(unsigned i=0;i<grid.size();++i)if(blocked_[i])grid[i]=nullptr;
        if(!grid[4] || (!grid[1] && !grid[3] && !grid[5] && !grid[7]))return {};
        // A diagonal needs both orthogonal neighbours.
        for(unsigned i:{0u,2u,6u,8u})
            if(!grid[i/3*3+1] || !grid[3+i%3])grid[i]=nullptr;
        return cache_.extend(grid);
    }
};

} // namespace ps2::renderer::gpu::hw::native_image
