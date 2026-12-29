#pragma once

#include "iop/kernel.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace ps2::iop {

// Address probes and the block comparison switch are developer options.
// A probe needs the individual instruction path, including branch delay slots.
class CpuProbes {
    std::vector<std::uint8_t> probes;

    static void probe(const Cpu &c, std::uint32_t pc) {
        const kernel::Thread *t = kernel::current();
        std::fprintf(stderr, "[iop-probe] 0x%08X a0 %08X a1 %08X a2 %08X a3 %08X v0 %08X v1 %08X s0 %08X s1 %08X ra %08X thread %d time %llu\n", pc, c.r[4], c.r[5], c.r[6],
                     c.r[7], c.r[2], c.r[3], c.r[16], c.r[17], c.r[31], t ? t->id : 0, static_cast<unsigned long long>(kernel::now()));
        static const char *reg = std::getenv("PS2_IOP_PROBE_MEM");
        if (reg) {
            const std::uint32_t base = phys(c.r[std::atoi(reg) & 31]);
            if (base + 64 <= kRamSize) {
                std::fprintf(stderr, "[iop-probe]   r%s:", reg);
                for (std::uint32_t i = 0; i < 16; ++i) std::fprintf(stderr, " %08X", ram32(base + i * 4));
                std::fprintf(stderr, "\n");
            }
        }
    }

public:
    bool blocks;

    CpuProbes() {
        const char *spec = std::getenv("PS2_IOP_PROBE");
        const char *setting = std::getenv("PS2_IOP_BLOCKS");
        blocks = !spec && !(setting && setting[0] == '0');
        if (!spec) return;
        probes.assign(kRamSize / 32, 0);
        for (const char *p = spec; *p;) {
            char *end = nullptr;
            const auto offset = ram_offset(static_cast<std::uint32_t>(std::strtoul(p, &end, 16)));
            probes[offset >> 5] |= static_cast<std::uint8_t>(1u << ((offset >> 2) & 7u));
            p = *end ? end + 1 : end;
        }
    }

    void step(const Cpu &c, std::uint32_t pc) const {
        if (probes.empty()) return;
        const auto offset = ram_offset(pc);
        if (probes[offset >> 5] & (1u << ((offset >> 2) & 7u))) probe(c, pc);
    }
};

}
