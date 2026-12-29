#pragma once
#include "ee/hw.hpp"
#include "vu_micro.hpp"
#include "ee/vu1.hpp"

#include <stdexcept>

namespace ps2 {
// Only the VU1 queue owner supplies these operations. The native scene
// has no VU1 backing store and rejects access before touching the queue.
void wait_for_vu_memory();

inline void invalidate_vu_code(unsigned unit) {
    if constexpr (vu::kUnitCount > 1) vu::code_changed(unit);
    else vu::code_changed();
}

enum class VuBus { ee, dma };
inline std::uint8_t *vu1_memory(std::uint32_t address, VuBus bus = VuBus::ee) {
    if constexpr (vu::kUnitCount == 1) {
        throw std::runtime_error(bus == VuBus::dma
            ? "Native scene received a retired VU1 DMA access"
            : "Native scene received a retired VU1 memory access");
    } else {
        // Retire VIF1 jobs before either bus can access the same storage.
        wait_for_vu_memory();
        return ((address & 0x4000u) ? g_vu1_mem : g_vu1_code) + (address & 0x3FFFu);
    }
}

inline std::uint8_t *vu1_window(std::uint32_t address, bool write) {
    auto *window = vu1_memory(address & ~15u, VuBus::dma);
    if (write && !(address & 0x4000u)) invalidate_vu_code(1);
    return window;
}
} // namespace ps2
