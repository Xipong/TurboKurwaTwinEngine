#pragma once

#include <cstdint>

namespace ps2::hw {

inline constexpr std::uint32_t kIntcStat = 0x1000F000u, kIntcMask = 0x1000F010u;
inline constexpr std::uint32_t kDmacStat = 0x1000E010u;

// The kernel acknowledges interrupt delivery independently of the latched
// state that guest code can observe and clear. Both survive a checkpoint.
struct InterruptRegisters {
    std::uint32_t intc_stat{}, intc_mask{}, intc_latched{}, dmac_stat{};

    void state(auto &stream) {
        stream.fields(intc_stat, intc_mask, intc_latched, dmac_stat);
    }

    std::uint32_t read_intc(bool interruptible) const {
        return intc_stat | (interruptible ? intc_latched : 0u);
    }

    void acknowledge_intc(unsigned cause) {
        if (cause < 32) intc_stat &= ~(1u << cause);
    }

    void clear_intc(std::uint32_t value) {
        intc_stat &= ~value;
        intc_latched &= ~value;
    }

    void write_dmac(std::uint32_t value) {
        dmac_stat &= ~(value & 0xFFFFu);
        dmac_stat ^= value & 0xFFFF0000u;
    }
};
extern InterruptRegisters irq;

std::uint32_t intc_pending();
void intc_raise(unsigned cause);
void intc_ack(unsigned cause);
bool intc_set_mask(unsigned cause, bool enabled);
std::uint32_t dmac_pending();
void dmac_ack(unsigned channel);
void dmac_raise(unsigned channel);
bool dmac_set_mask(unsigned channel, bool enabled);

// INTC_STAT is polled directly from the EE memory slow path.
std::uint32_t read_intc_stat();
// Increment on every other slow memory access or syscall to break polling.
extern std::uint64_t g_slow_seq;
std::uint64_t spin_skipped_cycles();
void reset_polling();

} // namespace ps2::hw
