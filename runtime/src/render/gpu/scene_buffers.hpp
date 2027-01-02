#pragma once
#include <at1/vulkan.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>

namespace ps2::renderer::gpu {

inline bool scene_buffer_fits(const At1VkLimits &limits,std::uint64_t size,At1VkBufferUsage usage) {
    return size<=limits.maxBufferSize &&
        (!(usage&At1VkBufferUsage_Storage) || size<=limits.maxStorageBufferBindingSize);
}
inline At1VkBuffer scene_buffer(At1VkDevice device,std::uint64_t size,At1VkBufferUsage usage) {
    At1VkBufferDescriptor desc{};
    desc.size=size;
    desc.usage=usage;
    return at1VkDeviceCreateBuffer(device,&desc);
}

// A failed allocation never consumes the old storage or advances capacity.
// The owner decides whether failure is recoverable during initialization.
inline bool grow_scene_buffer(At1VkBuffer &buffer,std::uint64_t &capacity,std::uint64_t bytes,
                              At1VkBufferUsage usage,std::uint64_t minimum,auto allocate) {
    if(buffer && bytes<=capacity)return false;
    const auto target=std::max({bytes,minimum,capacity<=UINT64_MAX/2 ? capacity*2 : capacity});
    const auto next=allocate(target,usage);
    if(!next)throw std::runtime_error("Cannot grow scene buffer");
    if(auto old=std::exchange(buffer,next))at1VkBufferRelease(old);
    capacity=target;
    return true;
}

using PublishedBuffer=std::shared_ptr<std::remove_pointer_t<At1VkBuffer>>;
// Queued bytes are not tied to the first encoder that uses the range.
inline PublishedBuffer upload_scene_range(At1VkDevice device,std::span<const std::byte> data,At1VkBufferUsage usage) {
    PublishedBuffer buffer(scene_buffer(device,data.size_bytes(),usage|At1VkBufferUsage_TransferDst),at1VkBufferRelease);
    if(!buffer || !at1VkUploadBuffer(device,buffer.get(),0,data.data(),data.size_bytes()))return {};
    return buffer;
}

// A mapped range becomes immutable at publication. Zero only the alignment
// tail: clearing the entire range before copying rewrites every byte twice.
inline PublishedBuffer resident_scene_buffer(At1VkDevice device,std::span<const std::byte> bytes,
                                             At1VkBufferUsage usage,At1VkText label) {
    At1VkBufferDescriptor desc{};
    desc.label=label;
    desc.size=std::max<std::size_t>(16,bytes.size());
    desc.usage=usage;desc.memory=At1VkMemory_Upload;
    PublishedBuffer buffer(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
    auto *mapped=buffer ? static_cast<std::byte *>(at1VkBufferHostPointer(buffer.get())) : nullptr;
    if(!mapped)throw std::runtime_error("Cannot map resident scene buffer");
    if(!bytes.empty())std::memcpy(mapped,bytes.data(),bytes.size());
    if(bytes.size()<desc.size)std::memset(mapped+bytes.size(),0,desc.size-bytes.size());
    if(!at1VkBufferFlush(buffer.get(),0,desc.size))throw std::runtime_error("Cannot publish resident scene buffer");
    return buffer;
}
} // namespace ps2::renderer::gpu
