#pragma once

#include <cstdint>

namespace ps2 {

struct WindowTarget {
    enum Kind { X11, Wayland, Win32 } kind = X11;
    void *display = nullptr;
    std::uint64_t window = 0;
    void *surface = nullptr;
    std::uint32_t width = 0, height = 0;
};

} // namespace ps2
