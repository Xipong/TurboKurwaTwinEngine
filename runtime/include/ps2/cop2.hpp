#pragma once
#include "ps2/cpu.hpp"

namespace ps2::cop2 {

inline std::uint32_t read(const Cpu &c, std::uint32_t reg) {
    const Vu0Regs &v = c.vu0;
    switch (reg) {
    case 16: return v.status;
    case 17: return v.mac;
    case 18: return v.clip;
    case 19: return 0x2E30u;
    case 20: return v.r;
    case 21: return v.i;
    case 22: return v.q;
    case 24: return v.vi24;
    case 26: return v.tpc >> 3;
    case 27: return v.cmsar0;
    // The guest observes completed microprograms, not host worker activity.
    case 29: return 0;
    case 31: return c.cmsar1;
    default: return 0;
    }
}

inline void write(Cpu &c, std::uint32_t reg, std::uint32_t value, auto launch) {
    Vu0Regs &v = c.vu0;
    switch (reg) {
    case 16: v.status = (v.status & 0x3Fu) | (value & 0xFC0u); break;
    case 18: v.clip = value & 0xFFFFFFu; break;
    case 20: v.r = value & 0x7FFFFFu; break;
    case 21: v.i = value; break;
    case 22: v.q = value; break;
    case 24: v.vi24 = value & 0x0C0Cu; break; // undocumented VI24 readback mask
    case 27: v.cmsar0 = value & 0xFFFFu; break;
    case 31:
        c.cmsar1 = value & 0xFFFFu;
        launch(c.cmsar1 * 8u);  // CMSAR1 counts microinstructions. The executor takes byte addresses.
        break;
    // MAC (17), the constant in 19, TPC (26) and VPU_STAT (29) are read only; the reserved registers
    // (23, 25, 30) and FBRST (28) take no value.
    default: break;
    }
}

} // namespace ps2::cop2
