#pragma once

#include "readback_pool.hpp"
#include <at1/vulkan.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace ps2::renderer::gpu::native_readback {

using Buffer=std::shared_ptr<std::remove_pointer_t<At1VkBuffer>>;
using Pool=ReadbackPool<Buffer::element_type>;

inline auto allocate(At1VkDevice device,std::uint64_t size,At1VkBufferUsage usage,
                     At1VkMemory memory=At1VkMemory_Readback) {
    auto descriptor=AT1_VK_BUFFER_DESCRIPTOR_INIT;
    descriptor.size=size;
    descriptor.usage=usage;
    descriptor.memory=memory;
    const auto result=at1VkDeviceCreateBuffer(device,&descriptor);
    if(!result)throw std::runtime_error("Cannot allocate native capture workspace");
    return std::unique_ptr<Buffer::element_type,decltype(&at1VkBufferRelease)>(result,at1VkBufferRelease);
}

// The producing fence is sufficient. Do not retain an admission turn or
// serialize other readers while the device is completing the copy.
inline void wait(At1VkDevice device,At1VkSubmissionIndex producing,const std::atomic<bool> &lost) {
    if(!producing || !at1VkDeviceWaitSubmitted(device,producing) || lost.load(std::memory_order_acquire))
        throw std::runtime_error("Cannot read completed native capture");
}
inline void invalidate(At1VkBuffer buffer,std::uint64_t size) {
    if(!at1VkBufferInvalidate(buffer,0,size))throw std::runtime_error("Cannot invalidate native capture");
}
inline const std::uint8_t *pixels(At1VkBuffer buffer) {
    const auto data=static_cast<const std::uint8_t *>(at1VkBufferHostPointer(buffer));
    if(!data)throw std::runtime_error("Cannot map completed native capture");
    return data;
}

} // namespace ps2::renderer::gpu::native_readback
