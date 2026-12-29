#pragma once

#include <cstdint>
#include "ps2/system.hpp"

inline void arm_profile_from(std::uint64_t frame, void (*arm)()) {
    if (ps2::frame_count() >= frame) { arm(); return; }
    auto previous = ps2::g_options.on_vblank;
    ps2::g_options.on_vblank = [previous, frame, arm, armed=false]() mutable {
        if (!armed && ps2::frame_count() >= frame) { armed = true; arm(); }
        if (previous) previous();
    };
}

void start_profile(std::uint64_t from_frame);
void write_profile(const char *path);
