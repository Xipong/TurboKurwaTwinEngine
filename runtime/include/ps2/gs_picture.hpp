#pragma once
#include <cstdint>

namespace ps2::gs {

// The frame identity and raster window travel together. No render-side
// reads of live EE registers, even if the mode changes before presentation.
template<class Frame>
struct Picture {
    Frame frame;
    std::uint32_t base, stride, format, x, y, width, height;
    bool field;
};

} // namespace ps2::gs