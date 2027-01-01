#pragma once

// Include after selecting the machine's RAM mapping.
#include "boot_image.hpp"
#include "ps2/ee_memory.hpp"

namespace ps2::ee {

enum class ImageMode { overlay, replace };

// Admission and destination validation must finish before touching the live
// machine. Quiesce its producers, discard the device bytes being replaced,
// then retire the old timeline while surviving bytes are still observable.
template<class Boot>
bool install_program(const auto &data, std::uint32_t &entry, Boot &boot, ImageMode mode) {
    if constexpr (requires { boot.admit_overlay(); })
        if (mode == ImageMode::overlay && !boot.admit_overlay()) return false;
    return load_image(data, entry, {g_spr, kScratchpadSize},
        [&](std::span<const Region> segments) {
            if constexpr (requires { boot.before_image(); }) boot.before_image();
            if (mode == ImageMode::replace) ram_overwrite(0, kRamSize);
            else for (const auto &segment : segments)
                if (!segment.scratch) ram_overwrite(segment.at, segment.extent());
            if constexpr (requires { boot.retire_image(); }) boot.retire_image();
            if (mode == ImageMode::replace) {
                fill_ram(0, 0, kRamSize);
                std::memset(g_spr, 0, kScratchpadSize);
            }
        },
        [](auto at, auto bytes) { fill_ram(at, 0, bytes); },
        [](auto at, auto source, auto bytes) { copy_to_ram(at, source, bytes, "boot:load_exec"); });
}

} // namespace ps2::ee
