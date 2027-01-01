#pragma once

#include "at1/vulkan_scene.hpp"
#include "at1_hd_xxhash.h"
#include "ps2/primitive_topology.hpp"
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <memory_resource>
#include <numeric>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace ps2::renderer::gpu::hw {

// Transient strips of up to 64 object-space points. Bit i selects the
// ordered triangle (i-2,i-1,i). A restart or a culled face leaves a gap.
// A page owns both streams, so retained draws can outlive cache eviction.
class NativeModelStrips {
    using Vertex=ps2::mesh::ModelVertex;
    using Page=std::shared_ptr<At1VkBufferImpl>;
public:
    struct Range {
        Page page;
        std::uint32_t first;
        // Logical bytes for this draw, independent of already resident vertices.
        std::size_t bytes;
    };
private:
    // The generation owns the page. Only returned ranges need an independent
    // reference, so evicting cached draws does not decrement per-row owners.
    struct Slice {
        std::uint32_t first,bytes;
    };
    struct Source {
        std::pmr::vector<Vertex> points;
        // Smooth vertices are immutable for this page. Different visibility
        // masks can reference the same source indices; flat colors cannot.
        std::pmr::vector<std::uint32_t> indices;
        std::uint64_t resident{};
        // Most sources are observed with one mask only. Keep that draw here
        // instead of paying for a second table node on the common first miss.
        std::uint64_t first_mask{};
        Slice first{};
        // A single publication is contiguous in rank order, even when its
        // source-position mask has holes. Only a second disjoint publication
        // needs a full source-to-page index table.
        std::uint32_t base{};
        bool more{};
        std::uint32_t rank_index(unsigned i) const {
            return base+std::popcount(resident&((std::uint64_t{1}<<i)-1));
        }
    };
    struct Variant {
        const Source *source;
        std::uint64_t mask;
        bool operator==(const Variant &) const=default;
    };
    struct VariantHash {
        std::size_t operator()(const Variant &v) const noexcept {
            return std::hash<const Source *>{}(v.source)^std::rotl(v.mask,17);
        }
    };
    // Two generations of transient values. A hash hit is only a candidate.
    // The encoder owns this pool. Recycle the rows on page rollover
    // without returning thousands of individual strips to the system heap.
    std::pmr::unsynchronized_pool_resource pool_;
    using Table=std::pmr::unordered_map<Variant,Slice,VariantHash>;
    Table cache_[2]{Table(&pool_),Table(&pool_)};
    using Sources=std::pmr::unordered_multimap<std::uint64_t,Source>;
    Sources sources_[2]{Sources(&pool_),Sources(&pool_)};
    static constexpr std::size_t capacity=8u<<20;
    Page page_[2];
    unsigned current_{};
    // Indices grow from the front so adjacent draws can merge. Vertices
    // grow from the back and are addressed by their absolute page index.
    std::size_t head_{},tail_{},published_head_{},published_tail_{},atom_{};
    std::byte *mapped_{};

    void roll(At1VkDevice device) {
        flush();
        if(!atom_) {
            At1VkLimits limits{};
            if(at1VkDeviceGetLimits(device,&limits)!=At1VkStatus_Success ||
               limits.nonCoherentAtomSize>capacity/sizeof(Vertex))
                throw std::runtime_error("Invalid model page limits");
            atom_=std::lcm<std::size_t>(sizeof(Vertex),std::max<std::size_t>(4,limits.nonCoherentAtomSize));
        }
        At1VkBufferDescriptor desc{};
        desc.label=at1VkText("Native model strips");desc.size=capacity;
        desc.usage=At1VkBufferUsage_Vertex|At1VkBufferUsage_Index;
        desc.memory=At1VkMemory_Upload;
        Page page(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
        auto *mapped=page ? static_cast<std::byte *>(at1VkBufferHostPointer(page.get())) : nullptr;
        if(!mapped)throw std::runtime_error("Cannot map model page");
        current_^=1;
        cache_[current_].clear();
        sources_[current_].clear();
        page_[current_]=std::move(page);mapped_=mapped;
        published_head_=head_=0;
        published_tail_=tail_=capacity/atom_*atom_;
        ++pages;
    }

    static bool equal_source(const Source &source,std::span<const Vertex> points) {
        return source.points.size()==points.size() &&
               !std::memcmp(points.data(),source.points.data(),points.size_bytes());
    }

    const Slice *cached(unsigned generation,const Source &s,std::uint64_t mask) const {
        if(s.first_mask==mask)return &s.first;
        if(!s.more)return nullptr;
        const auto &cache=cache_[generation];
        const auto it=cache.find(Variant{&s,mask});
        return it==cache.end() ? nullptr : &it->second;
    }

    Slice pack(At1VkDevice device,std::span<const Vertex> points,std::uint64_t faces,bool flat,
               std::uint64_t hash,Source *&source) {
        const auto corners=3*std::popcount(faces);
        const auto needed=faces | (faces>>1) | (faces>>2);
        const auto count=flat ? corners : std::popcount(needed);
        const auto bytes=count*sizeof(Vertex)+corners*sizeof(std::uint32_t);
        auto missing=needed & ~(source ? source->resident : 0);
        auto added=flat ? corners : std::popcount(missing);
        auto physical=added*sizeof(Vertex)+corners*sizeof(std::uint32_t);
        if(!page_[current_] || head_+physical>tail_) {
            roll(device);
            // Absolute indices refer to the current buffer only. A retained
            // draw on the old page cannot supply vertices for this one.
            source=nullptr;missing=needed;added=count;physical=bytes;
        }
        if(!source)source=&sources_[current_].emplace(hash,Source{
            {points.begin(),points.end(),&pool_},std::pmr::vector<std::uint32_t>(&pool_),0})->second;
        // At most 62 triangles from one 64-point source.
        const Slice range{std::uint32_t(head_/sizeof(std::uint32_t)),std::uint32_t(bytes)};
        tail_-=added*sizeof(Vertex);
        auto next=std::uint32_t(tail_/sizeof(Vertex));
        // Indexed drawing generalizes substring containment: publish the
        // new source positions once, retain all existing vertex addresses.
        // The indices still spell each triangle in its authored order.
        if(!flat && missing) {
            if(!source->resident) {
                source->base=next;
                while(missing) {
                    const unsigned i=std::countr_zero(missing);
                    const unsigned n=std::countr_one(missing>>i);
                    std::memcpy(mapped_+next*sizeof(Vertex),points.data()+i,n*sizeof(Vertex));
                    next+=n;
                    // Clear the lowest run, including the 64-bit all-ones case.
                    missing&=missing+(std::uint64_t{1}<<i);
                }
            } else {
                if(source->indices.empty()) {
                    source->indices.resize(points.size());
                    auto prior=source->base;
                    for(auto bits=source->resident;bits;bits&=bits-1)
                        source->indices[std::countr_zero(bits)]=prior++;
                }
                while(missing) {
                    const unsigned i=std::countr_zero(missing);
                    missing&=missing-1;
                    std::memcpy(mapped_+next*sizeof(Vertex),&points[i],sizeof(Vertex));
                    source->indices[i]=next++;
                }
            }
            source->resident|=needed;
        }
        if(!flat && source->indices.empty()) {
            ps2::mesh::for_each_strip_triangle(faces,[&](unsigned,unsigned,unsigned last) {
                // All three neighboring source positions are present.
                const auto end=source->rank_index(last);
                const std::uint32_t indices[]{end-2,end-1,end};
                std::memcpy(mapped_+head_,indices,sizeof indices);
                head_+=sizeof indices;
            });
        } else ps2::mesh::for_each_strip_triangle(faces,[&](unsigned first,unsigned middle,unsigned last) {
            std::uint32_t indices[3];
            if(flat) {
                const auto &color=points[last];
                for(unsigned i=first;i<=last;++i) {
                    const auto &p=points[i];
                    const Vertex vertex{p.x,p.y,p.z,p.u,p.v,color.r,color.g,color.b,color.a};
                    std::memcpy(mapped_+next*sizeof(Vertex),&vertex,sizeof vertex);
                    ++next;
                }
                indices[0]=next-3;indices[1]=next-2;indices[2]=next-1;
            } else {
                indices[0]=source->indices[first];indices[1]=source->indices[middle];indices[2]=source->indices[last];
            }
            std::memcpy(mapped_+head_,indices,sizeof indices);
            head_+=sizeof indices;
        });
        uploaded+=physical;
        reused+=bytes-physical;
        return range;
    }
public:
    // uploaded/reused count actual writes and bytes avoided, respectively.
    std::uint64_t pages{},uploaded{},hits{},misses{},reused{};
    NativeModelStrips()=default;
    NativeModelStrips(const NativeModelStrips &)=delete;
    NativeModelStrips &operator=(const NativeModelStrips &)=delete;

    void flush() {
        if(head_==published_head_)return;
        if(!at1VkBufferFlush(page_[current_].get(),published_head_,head_-published_head_) ||
           (tail_!=published_tail_ && !at1VkBufferFlush(page_[current_].get(),tail_,published_tail_-tail_)))
            throw std::runtime_error("Cannot publish model page");
        // A subsequent write or flush must not touch an in-flight atom.
        published_head_=head_=(head_+atom_-1)/atom_*atom_;
        published_tail_=tail_=tail_/atom_*atom_;
    }
    Range acquire(At1VkDevice device,std::span<const Vertex> points,std::uint64_t faces,bool flat) {
        if(!faces || (faces&3) || points.size()>64 || std::size_t(std::bit_width(faces))>points.size())
            throw std::invalid_argument("Invalid model strip");
        // The first two points can never end a triangle. Use a vacant bit for flat shading.
        const auto hash=XXH3_64bits(points.data(),points.size_bytes());
        const auto mask=faces|std::uint64_t(flat);
        Source *source=nullptr;
        for(unsigned i:{current_,1-current_}) {
            const auto [first,last]=sources_[i].equal_range(hash);
            for(auto it=first;it!=last;++it) {
                auto &s=it->second;
                const auto *r=cached(i,s,mask);
                // Old pages may reuse a complete draw but never just its vertices.
                if((!r && i!=current_) || !equal_source(s,points))continue;
                if(r) {
                    ++hits;reused+=r->bytes;
                    return {page_[i],r->first,r->bytes};
                }
                source=&s;
                break;
            }
        }
        ++misses;
        auto range=pack(device,points,faces,flat,hash,source);
        if(!source->first_mask) {
            source->first_mask=mask;source->first=range;
        } else {
            cache_[current_].emplace(Variant{source,mask},range);
            source->more=true;
        }
        return {page_[current_],range.first,range.bytes};
    }
};

} // namespace ps2::renderer::gpu::hw
