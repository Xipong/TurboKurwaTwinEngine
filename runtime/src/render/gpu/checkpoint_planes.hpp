#pragma once

#include "native_readback.hpp"
#include "ps2/state_stream.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace ps2::renderer::gpu {

// Each mapped span borrows its staging allocation. A checkpoint owner can
// retain the allocation along with the span after this batch goes away.
struct SurfacePlaneReadback {
    At1VkTexture texture{};
    unsigned width{},height{};
    At1VkImageAspect aspect{};
    native_readback::Buffer staging{};
    std::span<std::uint32_t> pixels{};

    std::uint64_t bytes() const {return std::uint64_t(width)*height*sizeof(std::uint32_t);}

    bool prepare(At1VkDevice device) {
        pixels={};
        if(!texture || !width || !height || width>16384 || height>16384)
            throw std::runtime_error("invalid native surface read extent");
        auto descriptor=At1VkBufferDescriptor{};
        descriptor.size=bytes();descriptor.usage=At1VkBufferUsage_TransferDst;
        descriptor.memory=At1VkMemory_Readback;
        auto buffer=at1VkDeviceCreateBuffer(device,&descriptor);
        if(!buffer)return false;
        staging.reset(buffer,at1VkBufferRelease);
        return true;
    }
    void encode(At1VkEncoder encoder) const {
        auto source=At1VkImageSlice{};
        source.texture=texture;source.aspect=aspect;
        auto destination=At1VkBufferSlice{};
        destination.buffer=staging.get();
        destination.layout={0,width,height};
        const At1VkImageSize extent{width,height,1};
        at1VkEncoderCopyTextureToBuffer(encoder,&source,&destination,&extent);
    }
    bool map() {
        if(!at1VkBufferInvalidate(staging.get(),0,bytes()))return false;
        auto *data=static_cast<std::uint32_t *>(at1VkBufferHostPointer(staging.get()));
        if(!data)return false;
        pixels={data,std::size_t(width)*height};
        return true;
    }
};

// The queue owner finishes and waits for one batch. The encoder is borrowed
// by both callbacks and remains owned here on every exit path.
template<class Before,class Export,class Submit>
bool capture_planes(At1VkDevice device,std::span<SurfacePlaneReadback> planes,
                    Before before,Export export_depth,Submit submit_and_wait) {
    if(planes.empty())return true;
    for(auto &plane:planes)if(!plane.prepare(device))return false;
    before();
    using Encoder=std::unique_ptr<std::remove_pointer_t<At1VkEncoder>,decltype(&at1VkEncoderRelease)>;
    Encoder encoder(at1VkBeginEncoding(device),at1VkEncoderRelease);
    if(!encoder)return false;
    export_depth(encoder.get());
    for(const auto &plane:planes)plane.encode(encoder.get());
    if(!submit_and_wait(encoder.get()))return false;
    return std::ranges::all_of(planes,[](auto &plane){return plane.map();});
}

// The count is in 32-bit texels. Preserve the physical bits, including D32.
inline void write_checkpoint_plane(ps2::state::Stream &state,std::span<const std::uint32_t> pixels,
                                   std::size_t expected) {
    if(!state.saving() || pixels.size()!=expected)throw std::runtime_error("incomplete checkpoint plane");
    state.count(pixels.size());
    state.bytes(const_cast<std::uint32_t *>(pixels.data()),pixels.size_bytes());
}

inline void read_checkpoint_plane(ps2::state::Stream &state,std::vector<std::uint32_t> &pixels,
                                  std::size_t expected) {
    if(!state.loading() || expected>UINT32_MAX)throw std::runtime_error("invalid checkpoint plane size");
    std::vector<std::uint32_t> restored;
    state.bounded_vec(restored,static_cast<std::uint32_t>(expected));
    if(restored.size()!=expected)throw std::runtime_error("incomplete checkpoint plane");
    pixels.swap(restored);
}

// Color is always stored at full size and validated before its D32 partner.
// A cleared depth buffer needs one word. Compare the bits, preserving signed
// zeros and NaN payloads. Raw integer depth keeps its own optional count.
inline void write_checkpoint_depth(ps2::state::Stream &state,std::span<const std::uint32_t> depth,
                                   std::span<const std::uint32_t> color) {
    if(depth.empty() || depth.size()!=color.size())throw std::runtime_error("incomplete checkpoint depth");
    const auto value=depth.front();
    if(std::ranges::all_of(depth,[value](auto word){return word==value;}))depth=depth.first(1);
    write_checkpoint_plane(state,depth,depth.size());
}

inline void read_checkpoint_depth(ps2::state::Stream &state,std::vector<std::uint32_t> &depth,
                                  std::span<const std::uint32_t> color) {
    if(!state.loading() || color.empty() || color.size()>UINT32_MAX)
        throw std::runtime_error("invalid checkpoint depth size");
    std::vector<std::uint32_t> restored;
    state.bounded_vec(restored,static_cast<std::uint32_t>(color.size()));
    if(restored.size()==1) {
        const auto value=restored.front();
        restored.resize(color.size(),value);
    }
    if(restored.size()!=color.size())throw std::runtime_error("incomplete checkpoint depth");
    depth.swap(restored);
}

} // namespace ps2::renderer::gpu
