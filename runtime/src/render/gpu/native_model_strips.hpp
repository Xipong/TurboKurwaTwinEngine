#pragma once

#include "at1/vulkan_scene.hpp"
#include "at1_hd_xxhash.h"
#include "ps2/primitive_topology.hpp"
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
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
        std::size_t bytes;
    };
private:
    struct Strip {
        std::pmr::vector<Vertex> source;
        std::uint64_t faces;
        bool flat;
        Range range;
    };
    // Two generations of transient values. A hash hit is only a candidate.
    // The encoder owns this pool. Recycle the rows on page rollover
    // without returning thousands of individual strips to the system heap.
    std::pmr::unsynchronized_pool_resource pool_;
    using Table=std::pmr::unordered_map<std::uint64_t,Strip>;
    Table cache_[2]{Table(&pool_),Table(&pool_)};
    static constexpr std::size_t capacity=8u<<20;
    Page page_;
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
        page_=std::move(page);mapped_=mapped;
        published_head_=head_=0;
        published_tail_=tail_=capacity/atom_*atom_;
        ++pages;
    }

    Range pack(At1VkDevice device,std::span<const Vertex> points,std::uint64_t faces,bool flat) {
        const auto corners=3*std::popcount(faces);
        const auto count=flat ? corners : std::popcount(faces | (faces>>1) | (faces>>2));
        const auto bytes=count*sizeof(Vertex)+corners*sizeof(std::uint32_t);
        if(!page_ || head_+bytes>tail_)roll(device);
        const Range range{page_,std::uint32_t(head_/sizeof(std::uint32_t)),bytes};
        tail_-=count*sizeof(Vertex);
        auto next=std::uint32_t(tail_/sizeof(Vertex));
        unsigned copied=0;
        // Visit triangles in draw order. A smooth triangle can reuse zero,
        // one or both preceding points. A flat one needs its own corners
        // because the last point supplies all three colors.
        ps2::mesh::for_each_strip_triangle(faces,[&](unsigned first,unsigned,unsigned last) {
            if(flat) {
                const auto &color=points[last];
                for(unsigned i=first;i<=last;++i) {
                    const auto &p=points[i];
                    const Vertex vertex{p.x,p.y,p.z,p.u,p.v,color.r,color.g,color.b,color.a};
                    std::memcpy(mapped_+next*sizeof(Vertex),&vertex,sizeof vertex);
                    ++next;
                }
            } else {
                for(unsigned i=std::max(first,copied);i<=last;++i) {
                    std::memcpy(mapped_+next*sizeof(Vertex),&points[i],sizeof(Vertex));
                    ++next;
                }
                copied=last+1;
            }
            const std::uint32_t indices[]{next-3,next-2,next-1};
            std::memcpy(mapped_+head_,indices,sizeof indices);
            head_+=sizeof indices;
        });
        uploaded+=bytes;
        return range;
    }
public:
    std::uint64_t pages{},uploaded{},hits{},misses{},reused{};
    NativeModelStrips()=default;
    NativeModelStrips(const NativeModelStrips &)=delete;
    NativeModelStrips &operator=(const NativeModelStrips &)=delete;

    void flush() {
        if(head_==published_head_)return;
        if(!at1VkBufferFlush(page_.get(),published_head_,head_-published_head_) ||
           !at1VkBufferFlush(page_.get(),tail_,published_tail_-tail_))
            throw std::runtime_error("Cannot publish model page");
        // A subsequent write or flush must not touch an in-flight atom.
        published_head_=head_=(head_+atom_-1)/atom_*atom_;
        published_tail_=tail_=tail_/atom_*atom_;
    }
    Range acquire(At1VkDevice device,std::span<const Vertex> points,std::uint64_t faces,bool flat) {
        if(!faces || (faces&3) || points.size()>64 || std::size_t(std::bit_width(faces))>points.size())
            throw std::invalid_argument("Invalid model strip");
        // The first two points can never end a triangle. Use a vacant bit for flat shading.
        const auto key=XXH3_64bits(points.data(),points.size_bytes()) ^ std::rotl(faces | std::uint64_t(flat),17);
        for(unsigned i:{current_,1-current_}) {
            const auto it=cache_[i].find(key);
            if(it==cache_[i].end())continue;
            const auto &s=it->second;
            if(flat==s.flat && faces==s.faces && points.size()==s.source.size() &&
               !std::memcmp(points.data(),s.source.data(),points.size_bytes())) {
                ++hits;reused+=s.range.bytes;
                return s.range;
            }
        }
        ++misses;
        auto range=pack(device,points,faces,flat);
        cache_[current_].insert_or_assign(key,Strip{{points.begin(),points.end(),&pool_},faces,flat,range});
        return range;
    }
};

} // namespace ps2::renderer::gpu::hw
