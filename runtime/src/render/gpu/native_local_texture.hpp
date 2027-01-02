#pragma once

#include "native_image_resources.hpp"
#include "native_material_binding.hpp"
#include "ps2/gs_local_memory.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace ps2::renderer::gpu::material {

// A TEX0 binding in GS local memory. Authored images already published by
// the game use native_image::Image directly and never need a VRAM snapshot.
struct LocalTexture {
    ImageBinding binding;
    std::uint64_t texa, bases1, bases2;
    unsigned top;

    LocalTexture(ImageBinding b,std::uint64_t alpha,std::uint64_t m1,std::uint64_t m2,unsigned last)
        : binding(b),texa(alpha) {
        // TFX belongs to the draw and CLD to the transfer. Keep the palette
        // address in the key so alternating banks do not evict each other.
        // The latched entries themselves still decide if a revision is valid.
        constexpr auto address_and_tcc=(1ull<<35)-1;
        constexpr auto palette_layout=0xffffffull<<37; // CBP, CPSM, CSM, CSA
        binding.tex0&=address_and_tcc|(gs::is_indexed(format())?palette_layout:0);
        const auto alpha_format=gs::is_indexed(format()) ? cpsm() : format();
        if(alpha_format==gs::PSMCT32 || (gs::is_indexed(format()) && alpha_format==gs::PSMCT24))texa=0;
        else texa&=0xff000080ffull; // TA0, AEM, TA1
        const auto region=[](bool active,unsigned shift) {return active ? 0xfffffull<<shift : 0ull;};
        binding.clamp&=15ull|region(b.clamp&2,4)|region(b.clamp&8,24);
        top=std::min({last,6u,std::max(tw(),th())});
        const auto mask=[](unsigned count) {return (1ull<<(20*count))-1;};
        bases1=m1&mask(std::min(top,3u));
        bases2=m2&mask(top>3?top-3:0);
    }
    auto operator<=>(const LocalTexture &) const = default;
    unsigned format() const { return (binding.tex0>>20)&63; }
    unsigned cpsm() const { return (binding.tex0>>51)&15; }
    unsigned tw() const { return std::min(10u,unsigned(binding.tex0>>26)&15); }
    unsigned th() const { return std::min(10u,unsigned(binding.tex0>>30)&15); }
    unsigned width() const { return 1u<<tw(); }
    unsigned height() const { return 1u<<th(); }

    struct Axis {
        unsigned size,mode,lo,hi;
        unsigned address(unsigned x) const {
            if(mode==2)return std::min(std::max(x,lo),hi);
            if(mode==3)return (x&lo)|hi;
            return x;
        }
    };
    struct Level {
        unsigned base,stride;
        Axis u,v;
        unsigned count() const { return u.size*v.size; }
    };
    Level level(unsigned i) const {
        const auto clamp=binding.clamp;
        const auto tb=i ? (i<=3?bases1:bases2)>>(20*((i-1)%3)) : binding.tex0;
        const auto axis=[&](unsigned size,unsigned mode,unsigned shift) {
            return Axis{std::max(1u,size>>i),unsigned(clamp>>mode)&3,
                        (unsigned(clamp>>shift)&1023)>>i,(unsigned(clamp>>(shift+10))&1023)>>i};
        };
        return {unsigned(tb)&16383,unsigned(tb>>14)&63,axis(width(),0,4),axis(height(),2,24)};
    }

    hw::native_image::Image capture_base(const gs::LocalMemory &memory) const {
        const auto l=level(0);
        return hw::native_image::capture_level({width(),height(),format()},[&](unsigned x,unsigned y) {
            return memory.read_pixel(format(),l.base,l.stride,x,y);
        });
    }

    // Decode an entire mip chain in upload order. Do not select the PSM,
    // convert palette alpha, or read a register for every indexed texel.
    void decode(const gs::LocalMemory &memory,std::span<const std::uint32_t> palette,
                std::vector<std::uint32_t> &pixels) const {
        const auto ta0=unsigned(texa)&255,ta1=unsigned(texa>>32)&255;
        const bool aem=texa&32768,tcc=(binding.tex0>>34)&1;
        if(palette.size()!=gs::palette_entries(format()))
            throw std::invalid_argument("Incomplete local texture palette");
        std::array<std::uint32_t,256> rgba;
        for(unsigned i=0;i<palette.size();++i) {
            const auto v=palette[i];
            const auto color=(cpsm()==gs::PSMCT32 || cpsm()==gs::PSMCT24)
                ? v : hw::native_image::expand16(v,ta0,ta1,aem);
            rgba[i]=texture_color(color,tcc);
        }
        unsigned count=0;
        for(unsigned i=0;i<=top;++i)count+=level(i).count();
        pixels.resize(count);
        auto dst=pixels.data();
        gs::LocalMemory::visit_format(format(),[&]<gs::Psm psm,unsigned> {
            for(unsigned i=0;i<=top;++i) {
                const auto l=level(i);
                for(unsigned y=0;y<l.v.size;++y) {
                    const auto sy=l.v.address(y);
                    for(unsigned x=0;x<l.u.size;++x) {
                        auto v=memory.read_pixel(psm,l.base,l.stride,l.u.address(x),sy);
                        if constexpr(gs::is_indexed(psm)) *dst++=rgba[v];
                        else {
                            if constexpr(psm==gs::PSMCT16 || psm==gs::PSMCT16S)
                                v=hw::native_image::expand16(v,ta0,ta1,aem);
                            if constexpr(psm==gs::PSMCT24)v=hw::native_image::expand24(v,ta0,aem);
                            *dst++=texture_color(v,tcc);
                        }
                    }
                }
            }
        });
        binding.pad_cutout(std::span(pixels),width(),height());
    }
};

struct TextureChecks {
    std::uint64_t cleanLevels{},cleanBytes{},verifiedLevels{},exactLevels{},memcmpArgBytes{};
};

// Track immutable source revisions independently of the descriptor lifetime.
// A revision can be selected again after its GPU binding has been evicted.
template<class Selection>
class LocalTextureCache {
    using Recency=std::list<LocalTexture>;
    struct Range { unsigned offset,begin,bytes; };
    struct Revision {
        std::array<Range,7> levels;
        std::vector<std::uint8_t> source;
        std::vector<std::uint32_t> palette;
        Selection selection{};
        Recency::iterator position;
        std::uint64_t stamp{};
        unsigned last{};
        bool opaque{};
        std::size_t charge() const { return source.capacity()+palette.capacity()*4; }
    };
    using Handle=std::shared_ptr<Revision>;
    std::map<LocalTexture,Handle> recent;
    Recency recency;
    std::size_t retained{};
    TextureChecks checks;
    gs::LocalMemory *bank;
    bool verify;

    void forget_oldest() {
        const auto it=recent.find(recency.back());
        retained-=it->second->charge();
        recent.erase(it);
        recency.pop_back();
    }
    bool matches(const gs::LocalMemory &memory,const Revision &rev,unsigned top) {
        for(unsigned i=0;i<=top;++i) {
            const auto &l=rev.levels[i];
            const auto saved=std::span(rev.source).subspan(l.begin,l.bytes);
            const auto match=memory.compare_snapshot(l.offset,saved,rev.stamp);
            if(!match.compared) {
                ++checks.cleanLevels;
                checks.cleanBytes+=l.bytes;
            } else {
                ++checks.exactLevels;
                checks.memcmpArgBytes+=match.compared;
            }
            if(verify) {
                ++checks.verifiedLevels;
                if(memory.compare_snapshot(l.offset,saved,0).equal!=match.equal)
                    throw std::runtime_error("GS texture page tracking disagrees with source bytes");
            }
            if(!match.equal)return false;
        }
        return true;
    }
    static void snapshot(const LocalTexture &t,const gs::LocalMemory &memory,Revision &rev) {
        unsigned bytes=0;
        for(unsigned i=0;i<=t.top;++i) {
            const auto l=t.level(i);
            // Axis sizes are powers of two. The last coordinate sets all
            // available bits for region repeat, even if the mask is sparse.
            const auto span=gs::LocalMemory::surface_range(t.format(),l.base,l.stride,
                l.u.address(0),l.v.address(0),l.u.address(l.u.size-1),l.v.address(l.v.size-1));
            rev.levels[i]={span.offset,bytes,span.bytes};
            bytes+=span.bytes;
        }
        rev.source.reserve(bytes);
        for(unsigned i=0;i<=t.top;++i) {
            const auto &l=rev.levels[i];
            const auto head=std::min(l.bytes,gs::kMemorySize-l.offset);
            const auto src=memory.data()+l.offset;
            rev.source.insert(rev.source.end(),src,src+head);
            if(head<l.bytes)rev.source.insert(rev.source.end(),memory.data(),memory.data()+(l.bytes-head));
        }
    }
public:
    explicit LocalTextureCache(gs::LocalMemory &memory,bool validate=false):bank(&memory),verify(validate) {}
    // A renderer reset replaces the whole cache. Move both containers
    // together so a revision's iterator keeps naming the same list node.
    LocalTextureCache(LocalTextureCache &&)=default;
    LocalTextureCache &operator=(LocalTextureCache &&)=default;
    const TextureChecks &stats() const { return checks; }

    Handle acquire(const LocalTexture &t,std::span<const std::uint32_t,512> clut,unsigned epoch,auto select) {
        auto &memory=*bank;
        // Compare only distinct latched entries, including a possible wrap.
        const auto n=gs::palette_entries(t.format());
        const auto [first,count]=gs::clut_range(t.binding.tex0);
        const auto head=std::min(count,512u-first);
        const auto a=clut.subspan(first,head),b=clut.first(count-head);
        auto pos=recent.find(t);
        auto slot=pos==recent.end() ? Handle{} : pos->second;
        if(slot && (!n || (!std::memcmp(slot->palette.data(),a.data(),a.size_bytes()) &&
                           (b.empty() || !std::memcmp(slot->palette.data()+head,b.data(),b.size_bytes())))) &&
           matches(memory,*slot,t.top)) {
            recency.splice(recency.begin(),recency,slot->position);
        } else {
            auto rev=std::make_shared<Revision>();
            rev->palette.reserve(n);
            rev->palette.assign(a.begin(),a.end());
            rev->palette.insert(rev->palette.end(),b.begin(),b.end());
            // Materialize the saturated I8 tail once for both lookup and decode.
            for(unsigned i=count;i<n;i+=16)
                rev->palette.insert(rev->palette.end(),a.end()-16,a.end());
            snapshot(t,memory,*rev);
            rev->selection=select(t,std::span<const std::uint32_t>(rev->palette));
            recency.push_front(t);
            rev->position=recency.begin();
            if(slot) {
                recency.erase(slot->position);
                retained-=slot->charge();
            }
            retained+=rev->charge();
            slot=std::move(rev);
            recent.insert_or_assign(t,slot);
            while(retained>(96u<<20) || recent.size()>2048)forget_oldest();
        }
        slot->stamp=memory.observe_memory();
        slot->last=epoch;
        return slot;
    }
    void advance(unsigned epoch) {
        while(!recency.empty() && epoch-recent.at(recency.back())->last>2)forget_oldest();
    }
};

// Resolve the addressed rectangle only. Native surfaces store alpha as
// UNORM8, while a GS color value of 128 already represents full coverage.
inline void write_color_rectangle(gs::LocalMemory &memory,unsigned format,unsigned base,unsigned stride,
                                  unsigned x,unsigned y,unsigned w,unsigned h,std::span<const std::uint32_t> rgba) {
    if(rgba.size()!=std::uint64_t(w)*h)throw std::invalid_argument("Invalid GS download extent");
    gs::LocalMemory::visit_format(format,[&]<gs::Psm psm,unsigned> {
        for(unsigned j=0;j<h;++j)for(unsigned i=0;i<w;++i) {
            const auto v=rgba[j*w+i];
            const auto a=((v>>24)+1)/2;
            const auto packed=psm==gs::PSMCT16 || psm==gs::PSMCT16S
                ? ((v>>3)&31) | ((v>>6)&0x3e0) | ((v>>9)&0x7c00) | ((a&128)<<8)
                : (v&0xffffff) | (a<<24);
            memory.write_pixel(psm,base,stride,x+i,y+j,packed);
        }
    });
}

struct ColorUpdate {
    unsigned x{},y{},width{},height{};
    std::vector<std::uint32_t> rgba;

    void upload(At1VkDevice device,At1VkTexture target) const {
        At1VkImageSlice dest{};
        dest.texture=target;dest.origin={x,y};
        const At1VkBufferPitch layout{0,width,height};
        const At1VkImageSize size{width,height,1};
        if(!at1VkUploadTexture(device,&dest,rgba.data(),rgba.size()*sizeof(rgba[0]),&layout,&size))
            throw std::runtime_error("Failed to update local color rectangle");
    }
};

// After a local move the destination in GS memory already accounts for
// overlap, transfer direction and swizzle. Patch that part of a live raster
// rather than discarding it. Unlike scanout, keep alpha for subsequent draws.
inline ColorUpdate local_color_update(const gs::LocalMemory &memory,const auto &regs,
                                      unsigned width,unsigned height,unsigned pixels_x,unsigned pixels_y) {
    const unsigned dst=regs.bitbltbuf>>32,base=dst&16383,stride=(dst>>16)&63;
    const unsigned x=(regs.trxpos>>32)&2047,y=(regs.trxpos>>48)&2047;
    const unsigned w=regs.trxreg&4095,h=(regs.trxreg>>32)&4095;
    if((regs.trxdir&3)!=2 || ((dst>>24)&63)!=gs::PSMCT32 || stride*64!=width ||
       !w || !h || x+w>width || y+h>height || x+w>2048 || y+h>2048 || !pixels_x || !pixels_y)return {};
    // Include exactly those physical pixels whose centers lie in [lo,hi).
    const auto edge=[](unsigned i,unsigned extent,unsigned pixels) {
        return unsigned((std::uint64_t(i)*pixels+(extent-1)/2)/extent);
    };
    ColorUpdate update;
    update.x=edge(x,width,pixels_x);update.y=edge(y,height,pixels_y);
    update.width=edge(x+w,width,pixels_x)-update.x;
    update.height=edge(y+h,height,pixels_y)-update.y;
    if(!update.width || !update.height)return {};
    update.rgba.resize(std::size_t(update.width)*update.height);
    for(unsigned j=0;j<h;++j) {
        const auto top=edge(y+j,height,pixels_y),bottom=edge(y+j+1,height,pixels_y);
        if(top==bottom)continue;
        auto *row=update.rgba.data()+std::size_t(top-update.y)*update.width;
        unsigned left=0;
        for(unsigned i=0;i<w;++i) {
            const auto right=edge(x+i+1,width,pixels_x)-update.x;
            const auto pixel=memory.read_pixel(gs::PSMCT32,base,stride,x+i,y+j);
            std::fill(row+left,row+right,texture_color(pixel,true));
            left=right;
        }
        for(unsigned k=1;k<bottom-top;++k)std::copy_n(row,update.width,row+std::size_t(k)*update.width);
    }
    return update;
}

inline void read_scanout(const gs::LocalMemory &memory,unsigned format,unsigned base,unsigned stride,
                         unsigned w,unsigned h,std::span<std::uint32_t> out,unsigned pitch) {
    if(w>pitch || std::uint64_t(pitch)*h>out.size())throw std::invalid_argument("Invalid GS scanout extent");
    gs::LocalMemory::visit_format(format,[&]<gs::Psm psm,unsigned> {
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x) {
            const auto pixel=memory.read_pixel(psm,base,stride,x,y);
            if constexpr(psm==gs::PSMCT16 || psm==gs::PSMCT16S)
                out[y*pitch+x]=hw::native_image::expand16(pixel,255,255,false);
            else out[y*pitch+x]=pixel|0xff000000;
        }
    });
}
} // namespace ps2::renderer::gpu::material
