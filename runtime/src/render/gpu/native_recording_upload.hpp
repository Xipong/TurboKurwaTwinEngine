#pragma once

#include "native_parameter_arena.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace ps2::renderer::gpu::hw {
using NativeUploadBuffer=std::shared_ptr<std::remove_pointer_t<At1VkBuffer>>;

// A cache belongs to one device and usage. Retained CPU owners protect future
// draws. An encoder reservation independently excludes pending GPU work, even
// when all CPU readers have already relinquished their shares.
struct NativeRecordingUpload {
    NativeUploadBuffer buffer;
    std::byte *mapped{};
    std::size_t slot{};
    bool allocated{};

    static NativeRecordingUpload reserve(At1VkDevice device,At1VkEncoder encoder,At1VkBufferUsage usage,
            std::span<NativeUploadBuffer> cache,std::uint64_t capacity,const char *label) {
        auto slot=cache.size();
        // Capacity-threshold matching: a smaller eligible page can serve
        // every request that fits it, and swapping it for a larger page
        // leaves the latter available for any subsequent larger request.
        // Match the smallest adequate page (ties retain slot order). This
        // is exact for a fixed available set, not a general online optimum.
        // Actual GPU availability is checked by the encoder reservation.
        auto lower=capacity;
        auto after=cache.size();
        for(;;) {
            auto best=cache.size();
            std::uint64_t best_size=0;
            for(std::size_t i=0;i<cache.size();++i) {
                const auto &page=cache[i];
                const auto size=page ? at1VkBufferGetSize(page.get()) : 0;
                if(!page || size<capacity) {
                    if(slot==cache.size() || i<slot)slot=i;
                    continue;
                }
                if(page.use_count()!=1 || size<lower ||
                   (size==lower && after!=cache.size() && i<=after))continue;
                if(size==lower) {
                    // Equal-capacity slots are already in tie order. Try
                    // them directly, keeping the fixed-size slab path linear
                    // even when several GPU reservations are unavailable.
                    if(auto *p=at1VkEncoderReserveUpload(encoder,page.get(),capacity))
                        return {page,static_cast<std::byte *>(p),i,false};
                    continue;
                }
                if(best==cache.size() || size<best_size) {
                    best=i;best_size=size;
                }
            }
            if(best==cache.size())break;
            const auto &page=cache[best];
            if(auto *p=at1VkEncoderReserveUpload(encoder,page.get(),capacity))
                return {page,static_cast<std::byte *>(p),best,false};
            // No host allocation or mutable probe list. Each failed GPU
            // reservation advances the ordered (size, slot) cursor.
            lower=best_size;after=best;
        }
        At1VkBufferDescriptor desc{};
        desc.label=at1VkText(label);desc.size=capacity;desc.usage=usage;desc.memory=At1VkMemory_Upload;
        NativeUploadBuffer page(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
        auto *p=page ? at1VkEncoderReserveUpload(encoder,page.get(),capacity) : nullptr;
        if(!p)throw std::runtime_error("Cannot reserve a Vulkan recording upload");
        if(slot<cache.size())cache[slot]=page;
        return {std::move(page),static_cast<std::byte *>(p),slot,true};
    }
    bool seal(At1VkEncoder encoder,std::uint64_t used) const {
        return at1VkEncoderSealUpload(encoder,buffer.get(),used);
    }
};

// One contiguous vertex stream is shared by the source and retained scenes.
template<class Vertex,std::size_t Slots>
class NativeVertexPages {
    static_assert(std::is_trivially_copyable_v<Vertex>);
    std::array<NativeUploadBuffer,Slots> cache_;
public:
    std::uint64_t uploads{},allocations{};
    NativeUploadBuffer write(At1VkDevice device,At1VkEncoder encoder,std::span<const Vertex> vertices) {
        if(vertices.empty())return {};
        const auto bytes=vertices.size_bytes();
        auto page=NativeRecordingUpload::reserve(device,encoder,At1VkBufferUsage_Vertex,
                                                 cache_,std::bit_ceil(bytes),"ordered scene vertices");
        std::memcpy(page.mapped,vertices.data(),bytes);
        if(!page.seal(encoder,bytes))throw std::runtime_error("Cannot publish Vulkan scene vertices");
        ++uploads;
        allocations+=page.allocated;
        return std::move(page.buffer);
    }
};

// Aligned slices share one flush per page. A retained receipt names a unique
// reservation, never a recycled buffer address. It is publishable to another
// recording only after the owner has successfully sealed the initialized bytes.
class NativeUploadSlab {
public:
    struct Receipt { std::uint64_t generation{},offset{},size{}; };
    struct Publication {
        std::uint64_t generation{},capacity{},bytes{};
        bool reused{};
    };
private:
    At1VkDevice device_;
    At1VkEncoder encoder_;
    At1VkBufferUsage usage_;
    std::span<NativeUploadBuffer> cache_;
    const char *label_;
    std::span<Publication> publications_;
    NativeRecordingUpload page_;
    std::uint64_t generation_{},recording_{},planned_offset_{},planned_window_{};
    std::uint64_t alignment_{},capacity_{},next_{},used_{},payload_{},published_{};
    bool cached_{};
    unsigned slices_{};

    static std::uint64_t identity() {
        static std::atomic<std::uint64_t> serial{};
        const auto id=serial.fetch_add(1,std::memory_order_relaxed)+1;
        if(!id)throw std::runtime_error("Vulkan upload identity exhausted");
        return id;
    }
    std::uint64_t align(std::uint64_t bytes) const {
        return (bytes+alignment_-1)/alignment_*alignment_;
    }
    void query_limits() {
        if(capacity_)return;
        At1VkLimits limits{};
        if(at1VkDeviceGetLimits(device_,&limits)!=At1VkStatus_Success)
            throw std::runtime_error("Cannot query Vulkan upload limits");
        const auto uniform=(usage_&At1VkBufferUsage_Uniform) ? limits.minUniformBufferOffsetAlignment : 1u;
        const auto storage=(usage_&At1VkBufferUsage_Storage) ? limits.minStorageBufferOffsetAlignment : 1u;
        // Only whole pages flush. Vertex fetch needs no descriptor alignment.
        alignment_=usage_==At1VkBufferUsage_Vertex ? 4u :
            std::max<std::uint64_t>({4,uniform,storage,limits.nonCoherentAtomSize});
        // An indirect reader may expose the entire page as storage.
        capacity_=std::min<std::uint64_t>({limits.maxBufferSize,limits.maxStorageBufferBindingSize,2ull<<20});
    }
    void acquire(std::size_t binding_range) {
        if(!fits_page(binding_range))
            throw std::runtime_error("Binding exceeds Vulkan upload page capacity");
        page_=NativeRecordingUpload::reserve(device_,encoder_,usage_,cache_,capacity_,label_);
        cached_=page_.slot<cache_.size();
        if(!publications_.empty()) {
            generation_=identity();
            // Invalidate the previous publication before exposing writable bytes.
            if(cached_)publications_[page_.slot]={generation_,capacity_};
        }
    }
public:
    NativeUploadSlab(At1VkDevice device,At1VkEncoder encoder,At1VkBufferUsage usage,
                     std::span<NativeUploadBuffer> cache,const char *label,std::span<Publication> publications={})
        :device_(device),encoder_(encoder),usage_(usage),cache_(cache),label_(label),publications_(publications),
         recording_(publications.empty() ? 0 : at1VkEncoderGetRecordingId(encoder)) {
        if(!publications.empty() && publications.size()!=cache.size())
            throw std::invalid_argument("Vulkan publication count does not match the page cache");
    }
    NativeUploadSlab(const NativeUploadSlab &)=delete;

    bool fits_page(std::uint64_t bytes) {
        query_limits();
        return bytes<=capacity_;
    }
    // Preserve logical page boundaries when reuse skips physical writes.
    std::uint64_t plan(std::uint64_t bytes) {
        query_limits();
        assert(bytes && bytes<=capacity_);
        if(bytes>capacity_-planned_offset_) { planned_offset_=0;++planned_window_; }
        planned_offset_+=align(bytes);
        return planned_window_;
    }
    std::uint64_t recording() const { return recording_; }

    template<class Write>
    NativeBufferSlice append(std::size_t bytes,std::size_t binding_range,Write write) {
        // A dynamic descriptor exposes the complete range even when a shader
        // reads just a prefix. Advance only by that initialized payload.
        if(!bytes || bytes>binding_range)
            throw std::logic_error("Invalid Vulkan upload payload or binding range");
        if(page_.buffer && binding_range>capacity_-next_ && !finish())
            throw std::runtime_error("Cannot seal a filled Vulkan upload page");
        if(!page_.buffer)acquire(binding_range);
        const auto offset=next_;
        std::memset(page_.mapped+used_,0,offset-used_);
        write(page_.mapped+offset);
        next_=std::min(capacity_,offset+align(bytes));
        used_=offset+bytes;payload_+=bytes;++slices_;
        return {page_.buffer.get(),offset,bytes};
    }
    template<class T>
    NativeBufferSlice append(const T &value) {
        static_assert(sizeof(T)%4==0);
        return append(sizeof(T),sizeof(T),[&](auto out){std::memcpy(out,&value,sizeof(T));});
    }
    Receipt receipt(const NativeBufferSlice &slice) const {
        assert(generation_ && slice.buffer==page_.buffer.get());
        return {generation_,slice.offset,slice.size};
    }
    NativeBufferSlice reuse(const Receipt &receipt) const {
        if(!receipt.generation || receipt.generation!=generation_ || receipt.offset>used_ ||
           receipt.size>used_-receipt.offset)return {};
        return {page_.buffer.get(),receipt.offset,receipt.size};
    }
    void mark_reused() {
        if(generation_ && cached_)publications_[page_.slot].reused=true;
    }
    bool finish() {
        if(!page_.buffer)return true;
        if(!page_.seal(encoder_,used_))return false;
        if(generation_ && cached_) {
            auto &publication=publications_[page_.slot];
            if(publication.generation==generation_)publication.bytes=used_;
        }
        published_+=used_;page_={};next_=used_=generation_=0;
        return true;
    }
    bool cached() const { return cached_; }
    unsigned slices() const { return slices_; }
    std::uint64_t payload_bytes() const { return payload_; }
    std::uint64_t copy_bytes() const { return published_+used_; }
};
} // namespace ps2::renderer::gpu::hw
