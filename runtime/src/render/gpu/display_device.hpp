#pragma once

#include "native_surface.hpp"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>

namespace ps2::renderer::gpu::display_device {

inline std::size_t length(At1VkStringView message) {
    if (!message.data) return 0;
    return message.length==AT1_VK_STRLEN ? std::strlen(message.data) : message.length;
}
inline int printable(At1VkStringView message,std::size_t limit=2048) {
    return static_cast<int>(std::min(length(message),limit));
}

// A callback can run inside a driver queue turn. Its only writable state
// is an atomic flag owned by the caller through final device release.
inline void lost(At1VkDevice,At1VkStringView message,void *userdata) noexcept {
    static_cast<std::atomic<bool> *>(userdata)->store(true,std::memory_order_release);
    std::fprintf(stderr,"[gpu] device lost: %.*s\n",printable(message),message.data ? message.data : "");
}

inline void failed(At1VkDevice,At1VkErrorType type,At1VkStringView message,void *userdata) noexcept {
    static_cast<std::atomic<bool> *>(userdata)->store(true,std::memory_order_release);
    std::fprintf(stderr,"[gpu] fatal error %d: %.*s\n",int(type),printable(message),message.data ? message.data : "");
}

inline At1VkInstance create_instance(bool warnings) {
    if (warnings) {
        at1VkSetLogCallback(+[](At1VkLogLevel level,At1VkStringView message,void *) {
            if (message.data) std::fprintf(stderr,"[vulkan] level=%u %.*s\n",unsigned(level),printable(message,4096),message.data);
        },nullptr);
        at1VkSetLogLevel(At1VkLogLevel_Warn);
    }
    return at1VkCreateInstance(nullptr);
}

// Accept a software device only when the caller explicitly requested an
// offscreen probe. Borrowed information stays valid while the device lives.
inline At1VkDevice open(At1VkInstance instance,At1VkDeviceDescriptor descriptor,std::atomic<bool> &failure,
                        At1VkDeviceInfo &info,At1VkLimits &limits) {
    descriptor.deviceLostCallbackInfo={lost,&failure};
    if (!descriptor.uncapturedErrorCallbackInfo.callback)
        descriptor.uncapturedErrorCallbackInfo={failed,&failure};
    using Owner=std::unique_ptr<std::remove_pointer_t<At1VkDevice>,decltype(&at1VkDeviceRelease)>;
    Owner device(at1VkCreateDevice(instance,&descriptor),at1VkDeviceRelease);
    if (!device) return nullptr;
    if (at1VkDeviceGetInfo(device.get(),&info)!=At1VkStatus_Success) {
        std::fprintf(stderr,"[gpu] cannot identify Vulkan device\n");
        return nullptr;
    }
    const bool software=info.deviceType==At1VkDeviceType_CPU;
    const auto *name=info.device.data ? info.device.data : "";
    if (software && descriptor.preference!=At1VkDevicePreference_Software) {
        std::fprintf(stderr,"[gpu] Vulkan CPU device refused (%.*s): native graphics requires a hardware GPU\n",
                     printable(info.device),name);
        return nullptr;
    }
    std::fprintf(stderr,"[gpu] Vulkan: %.*s (%.*s)%s\n",printable(info.device),name,
                 printable(info.description),info.description.data ? info.description.data : "",software ? " (software device)" : "");
    if (at1VkDeviceGetLimits(device.get(),&limits)!=At1VkStatus_Success) {
        std::fprintf(stderr,"[gpu] cannot query Vulkan device limits\n");
        return nullptr;
    }
    return device.release();
}
} // namespace ps2::renderer::gpu::display_device
