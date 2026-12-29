#pragma once

#include "ee/hw.hpp"
#include "ps2/machine.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace ps2::gs {

// GIF_CTRL resets the transport only. FIFO occupancy is supplied by its
// owner, in quadwords. A mask alone never inserts data into the FIFO.
struct GifControl {
    bool intermittent{}, path3_masked{};

    static bool is_stat(std::uint32_t address) { return (address & 0xf0u) == 0x20u; }
    std::uint32_t read(std::uint32_t address, std::size_t held = 0) const {
        if (!is_stat(address)) return 0;
        const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(held, 16));
        return unsigned(intermittent) | (unsigned(path3_masked) << 1) | (count << 24);
    }
    bool write(std::uint32_t address, std::uint32_t value) {
        switch (address & 0xf0u) {
        case 0x00:
            if (value & 1u) { *this = {}; return true; }
            break;
        case 0x10: intermittent = value & 1u; break;
        }
        return false;
    }
};

// The EE owns CSR, IMR and field parity even on a native scene path with
// no command transport. CSR.RESET does not change the video field or IMR.
struct Registers {
    static constexpr std::uint64_t initial = 0x551b4000ull;
    std::uint64_t status = initial, interrupt_mask = 0x7f00;
    bool odd_field{};
    std::uint32_t finish_pending{};

    std::uint64_t read(std::uint32_t address) const {
        switch (address & 0x1fffu) {
        case 0x1000: return status | (odd_field ? 0x2000u : 0u);
        case 0x1010: return interrupt_mask;
        default: return 0;
        }
    }
    void raise(std::uint32_t bit) {
        status |= bit;
        if (!(interrupt_mask & (bit << 8))) hw::intc_raise(0);
    }
    void vblank() {
        odd_field = !odd_field;
        raise(8);
    }
    bool write(std::uint32_t address, std::uint64_t value) {
        switch (address & 0x1ff0u) {
        case 0x1000:
            // Reset takes priority over W1C. A combined write cannot
            // reassert an interrupt from a FINISH about to be discarded.
            if (value & 0x200u) {
                status = initial;
                finish_pending = 0;
                return true;
            }
            status &= ~(value & 0x1fu);
            if ((value & 2u) && finish_pending) {
                --finish_pending;
                raise(2);
            }
            break;
        case 0x1010:
            interrupt_mask = value;
            if (status & ~(interrupt_mask >> 8) & 0x1fu) hw::intc_raise(0);
            break;
        }
        return false;
    }
};

// The EE packet scanner feeds SIGNAL/FINISH/LABEL once, independently of
// rasterization. A delivered but unacknowledged FINISH and a queued event
// are distinct checkpoint state.
struct PacketRegisters : Registers {
    static constexpr std::uint64_t finish_delay = 1000;
    std::uint64_t busdir{}, siglblid{};
    std::uint32_t finish_queued{};

    void reset() {
        cancel_event(hw::kEventGsFinish);
        *this = {};
    }
    std::uint64_t read(std::uint32_t address) const {
        switch (address & 0x1fffu) {
        case 0x1040: return busdir;
        case 0x1080: return siglblid;
        default: return Registers::read(address);
        }
    }
    bool write(std::uint32_t address, std::uint64_t value) {
        switch (address & 0x1ff0u) {
        case 0x1040: busdir = value; return false;
        case 0x1080: siglblid = value; return false;
        }
        if (!Registers::write(address, value)) return false;
        cancel_event(hw::kEventGsFinish);
        finish_queued = 0;
        return true;
    }
    void schedule_finish() {
        schedule(hw::kEventGsFinish, now() + finish_delay, [this] { finish(); });
    }
    void finish() {
        if (status & 2u) ++finish_pending;
        else raise(2);
        if (finish_queued) {
            --finish_queued;
            schedule_finish();
        }
    }
    void signal(std::uint32_t reg, std::uint64_t value) {
        if (reg == 0x61) {
            if (scheduled_at(hw::kEventGsFinish) == UINT64_MAX) schedule_finish();
            else ++finish_queued;
        } else if (reg == 0x60 || reg == 0x62) {
            const unsigned shift = reg == 0x60 ? 0 : 32;
            const auto mask = (value >> 32) << shift;
            siglblid = (siglblid & ~mask) | ((value << shift) & mask);
            if (reg == 0x60) raise(1);
        }
    }
};

} // namespace ps2::gs
