#pragma once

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

// Host WindowTarget enums are local to each ABI. Map named handles rather
// than treating the numeric kind or a window ID as an interchangeable HWND.
template<class Target>
std::optional<At1VkSurfaceDescriptor> surface_descriptor(const Target &target) {
    At1VkNativeSurfaceKind kind{};
    switch (target.kind) {
    case Target::Win32:
        if (!target.surface) return {};
        kind = At1VkNativeSurfaceKind_Win32;
        break;
    case Target::X11:
        if (!target.display || !target.window) return {};
        kind = At1VkNativeSurfaceKind_Xlib;
        break;
    case Target::Wayland:
        if (!target.display || !target.surface) return {};
        kind = At1VkNativeSurfaceKind_Wayland;
        break;
    default: return {};
    }
    return At1VkSurfaceDescriptor{kind, target.display, target.surface, target.window};
}

} // namespace ps2::renderer::gpu
