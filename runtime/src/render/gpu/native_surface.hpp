#pragma once

#include "ps2/window_target.hpp"
#include <at1/vulkan.h>
#include <cstdlib>
#include <optional>

namespace ps2::renderer::gpu {

// Only explicitly requested offscreen probes may select a CPU device.
// A windowed session never silently falls back to software rendering.
inline At1VkDevicePreference device_preference(At1VkSurface surface) {
    if (!surface && std::getenv("AT1_TEST_SOFTWARE_ADAPTER")) return At1VkDevicePreference_Software;
    return std::getenv("PS2_GPU_LOW_POWER") ? At1VkDevicePreference_LowPower :
                                              At1VkDevicePreference_HighPerformance;
}

inline std::optional<At1VkSurfaceDescriptor> surface_descriptor(const WindowTarget &target) {
    At1VkNativeSurfaceKind kind{};
    switch (target.kind) {
    case WindowTarget::Win32:
        if (!target.surface) return {};
        kind = At1VkNativeSurfaceKind_Win32;
        break;
    case WindowTarget::X11:
        if (!target.display || !target.window) return {};
        kind = At1VkNativeSurfaceKind_Xlib;
        break;
    case WindowTarget::Wayland:
        if (!target.display || !target.surface) return {};
        kind = At1VkNativeSurfaceKind_Wayland;
        break;
    default: return {};
    }
    return At1VkSurfaceDescriptor{kind, target.display, target.surface, target.window};
}

} // namespace ps2::renderer::gpu
