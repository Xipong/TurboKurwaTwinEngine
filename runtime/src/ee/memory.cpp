#include "ee/hw.hpp"
#include "ipu/ipu.hpp"
#include "ee/vu_memory.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ps2/ram_publication.inl"

namespace ps2 {

alignas(64) std::uint8_t g_ram[kRamSize + 64];
alignas(64) std::uint8_t g_spr[kScratchpadSize];
alignas(64) std::uint8_t g_vu0_code[4096];
alignas(64) std::uint8_t g_vu0_mem[4096];

namespace {

enum class Region { Scratchpad, Io, Vu, Rom, None };

struct Target {
    Region region;
    std::uint8_t *host;
    std::uint32_t address;
};

std::uint8_t *vu_memory(std::uint32_t p) {
    switch ((p >> 12) & 0xFu) {
    case 0x0: return g_vu0_code + (p & 0xFFFu);
    case 0x4: return g_vu0_mem + (p & 0xFFFu);
    case 0x8: case 0x9: case 0xA: case 0xB:
    case 0xC: case 0xD: case 0xE: case 0xF: {
        if constexpr (vu::kUnitCount > 1) {
            static const bool trace = std::getenv("PS2_TRACE_VU_ACCESS") != nullptr;
            static int shown = 0;
            if (trace && shown++ < 40)
                std::fprintf(stderr, "[vu1-ee] the EE touches VU1 memory at 0x%08X (pc 0x%08X, frame %llu)\n",
                             p, g_cpu.pc, static_cast<unsigned long long>(frame_count()));
        }
        return vu1_memory(p);
    }
    default: return nullptr;
    }
}

// RAM mirrors have already been handled. Keep the original virtual address
// only for fault reports; do not translate it a second time here.
Target resolve_non_ram(std::uint32_t p) {
    if ((p >> 14) == (kScratchpadBase >> 14)) return {Region::Scratchpad, g_spr + (p & (kScratchpadSize - 1)), p};
    if (p >= 0x11000000u && p < 0x11010000u) {
        if (std::uint8_t *host = vu_memory(p)) {
            return {Region::Vu, host, p};
        }
    }
    if (p >= 0x10000000u && p < 0x13000000u) return {Region::Io, nullptr, p};
    if (p >= 0x1FC00000u && p < 0x20000000u) return {Region::Rom, nullptr, p};
    return {Region::None, nullptr, p};
}

// PS2_TRAP_UNMAPPED=1 (porting work): the first access to an address that is not memory also prints the main registers and the
// return addresses found on the stack (a word that points just behind a jal/jalr counts), the guest's call chain, so one can see
// who handed the function its bad pointer. The scan is a guess: a left-over value on the stack can look like a return address.
void trap_unmapped(const char *what, std::uint32_t a) {
    static const bool on = std::getenv("PS2_TRAP_UNMAPPED") != nullptr;
    static int shown = 0;
    if (!on || shown++ >= 3) return;
    std::fprintf(stderr, "[trap] %s at 0x%08X, frame %llu, pc 0x%08X\n", what, a, static_cast<unsigned long long>(frame_count()), g_cpu.pc);
    static const char *const names[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                          "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
    for (int i = 1; i < 32; ++i) std::fprintf(stderr, "%s=%08X%s", names[i], g_cpu.r[i].w[0], (i % 8 == 7) ? "\n" : " ");
    std::fprintf(stderr, "\n[trap] return addresses on the stack:");
    const std::uint32_t sp = g_cpu.r[29].w[0];
    for (std::uint32_t off = 0; off < 0x800 && (sp & (kRamSize - 1)) + off + 4 <= kRamSize; off += 4) {
        std::uint32_t v, before;
        std::memcpy(&v, ram_access_range((sp + off) & (kRamSize - 1),4), 4);
        if (v < 0x100000u || v >= 0x800000u || (v & 3u)) continue;
        std::memcpy(&before, ram_access_range(v-8,4), 4);
        const bool jal = (before >> 26) == 3u, jalr = (before >> 26) == 0u && (before & 0x3Fu) == 9u;
        if (jal || jalr) std::fprintf(stderr, " [sp+%X]=%08X%s", off, v, jal ? "" : "(jalr)");
    }
    std::fprintf(stderr, "\n");
}

void unmapped(const char *what, std::uint32_t a) {
    std::fprintf(stderr, "[mem] %s at unmapped 0x%08X (pc 0x%08X)\n", what, a, g_cpu.pc);
    trap_unmapped(what, a);
}

template <typename T>
T read_slow(std::uint32_t a, std::uint32_t p) {
    const Target t = resolve_non_ram(p);
    if (t.host) {
        T v;
        std::memcpy(&v, t.host, sizeof v);
        return v;
    }
    if (t.region == Region::Io) {
        if constexpr (sizeof(T) == 8) return hw::read64(t.address);
        else {
            const std::uint32_t word = hw::read32(t.address & ~3u);
            return static_cast<T>(word >> ((t.address & 3u) * 8u));
        }
    }
    if (t.region != Region::Rom) unmapped("read", a);
    return 0;
}

// A quadword write replaces VU instructions just like a scalar write. The
// VU1 thread was drained by resolve_non_ram before touching its code.
template <typename T>
void write_host(const Target &t, const T &v) {
    std::memcpy(t.host, &v, sizeof v);
    if (t.region == Region::Vu && (t.address & 0x4000u) == 0) invalidate_vu_code((t.address >> 15) & 1u);
}

template <typename T>
void write_slow(std::uint32_t a, std::uint32_t p, T v) {
    const Target t = resolve_non_ram(p);
    if (t.host) {
        write_host(t, v);
        return;
    }
    if (t.region == Region::Io) {
        if constexpr (sizeof(T) == 8) hw::write64(t.address, v);
        else hw::write32(t.address, static_cast<std::uint32_t>(v));
        return;
    }
    unmapped("write", a);
}

}

std::uint32_t physical(std::uint32_t a) {
    return ram_address::physical(a);
}

namespace {

constexpr std::uint32_t kIpuBase = 0x10002000u;  // the IPU registers, 0x10002000..0x1000203F

// Direct IPU accesses during movie playback need no alias translation. A
// mirrored register still takes the same helper after physical(). Count each
// guest access once for spin_watch, including a pair of 32-bit IPU registers.
template <typename T>
inline bool ipu_register(std::uint32_t a) {
    return a - kIpuBase < (sizeof(T) == 8 ? 0x38u : 0x40u);
}

template <typename T>
inline T ipu_load(std::uint32_t p) {
    if constexpr (sizeof(T) == 8) {
        return ipu::read64(p);
    } else {
        return ipu::read32(p & ~3u) >> ((p & 3u) * 8u);
    }
}

template <typename T>
inline void ipu_store(std::uint32_t p, T v) {
    ipu::write32(p, static_cast<std::uint32_t>(v));
    if constexpr (sizeof(T) == 8) ipu::write32(p + 4, static_cast<std::uint32_t>(v >> 32));
}

inline std::uint8_t *ram_mirror(std::uint32_t p, std::size_t bytes) {
    return p < 0x10000000u ? ram_access_range(p & (kRamSize - 1), bytes) : nullptr;
}

template <typename T>
inline T load_fast(std::uint32_t a) {
    ++hw::g_slow_seq;
    if constexpr (sizeof(T) >= 4) {
        if (ipu_register<T>(a)) return ipu_load<T>(a);
    }
    const std::uint32_t p = physical(a);
    if (const std::uint8_t *host = ram_mirror(p, sizeof(T))) return load<T>(host);
    if constexpr (sizeof(T) >= 4) {
        if (ipu_register<T>(p)) return ipu_load<T>(p);
    }
    return read_slow<T>(a, p);
}

template <typename T>
inline void store_fast(std::uint32_t a, T v) {
    ++hw::g_slow_seq;
    if constexpr (sizeof(T) >= 4) {
        if (ipu_register<T>(a)) return ipu_store(a, v);
    }
    const std::uint32_t p = physical(a);
    if (p < 0x10000000u) {
        ram_detail::mirror_store(p & (kRamSize - 1), v);
        return;
    }
    if constexpr (sizeof(T) >= 4) {
        if (ipu_register<T>(p)) return ipu_store(p, v);
    }
    write_slow(a, p, v);
}

}

std::uint8_t slow_ld8(std::uint32_t a) { return load_fast<std::uint8_t>(a); }
std::uint16_t slow_ld16(std::uint32_t a) { return load_fast<std::uint16_t>(a); }
std::uint32_t slow_ld32(std::uint32_t a) {
    // INTC_STAT is read in a tight loop by every game that waits for the next picture (sceGsSyncV): a short way for it, same value
    if (a == 0x1000F000u || a == 0xB000F000u) return hw::read_intc_stat();
    return load_fast<std::uint32_t>(a);
}
std::uint64_t slow_ld64(std::uint32_t a) { return load_fast<std::uint64_t>(a); }

void slow_ld128(std::uint32_t a, Reg128 &out) {
    ++hw::g_slow_seq;
    const auto p = physical(a);
    if (const std::uint8_t *host = ram_mirror(p, sizeof out)) {
        std::memcpy(&out, host, 16);
        return;
    }
    const Target t = resolve_non_ram(p);
    if (t.host) std::memcpy(&out, t.host, 16);
    else if (t.region == Region::Io) hw::read128(t.address, out);
    else std::memset(&out, 0, 16);
}

void slow_st8(std::uint32_t a, std::uint8_t v) { store_fast(a, v); }
void slow_st16(std::uint32_t a, std::uint16_t v) { store_fast(a, v); }
void slow_st32(std::uint32_t a, std::uint32_t v) { store_fast(a, v); }
void slow_st64(std::uint32_t a, std::uint64_t v) { store_fast(a, v); }

void slow_st128(std::uint32_t a, const Reg128 &v) {
    ++hw::g_slow_seq;
    const auto p = physical(a);
    if (p < 0x10000000u) {
        ram_detail::mirror_store(p & (kRamSize - 1), v);
        return;
    }
    const Target t = resolve_non_ram(p);
    if (t.host) write_host(t, v);
    else if (t.region == Region::Io) hw::write128(t.address, v);
    else unmapped("write128", a);
}

}
