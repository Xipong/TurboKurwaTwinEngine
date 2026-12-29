#pragma once

// Exercise the ps2sdk reset sequence with EE registers and a real SIF DMA.
#include "iop/kernel.hpp"
#include "iop/sif.hpp"
#include "ps2/memory.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
namespace iop = ps2::iop;
namespace kernel = ps2::iop::kernel;
namespace sif = ps2::sif;

int failed = 0;
void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}

constexpr std::uint32_t kSifInit = 0x10000, kCmdInit = 0x20000, kBootEnd = 0x40000;   // SMFLAG bits (ps2sdk sifdma.h)
constexpr std::uint32_t kPacket = 0x00120000, kList = 0x00121000;                       // an outgoing packet and its DMA list
constexpr std::uint32_t kAll = kSifInit | kCmdInit | kBootEnd;

// The EE sends one DMA transfer (sceSifSetDma with a single entry) of `size` bytes at kPacket to `dest`.
std::uint32_t ee_dma(std::uint32_t dest, std::uint32_t size) {
    ps2::st32(kList, kPacket); ps2::st32(kList + 4, dest); ps2::st32(kList + 8, size); ps2::st32(kList + 12, 0);
    return sif::set_dma(kList, 1);
}

// ps2sdk SifIopReset(arg, mode) then SifIopSync(): the register writes and the one DMA transfer, in its order.
void ee_iop_reset(const char *arg, std::uint32_t mode = 0, std::uint32_t cid = 0x80000003u) {
    std::memset(ps2::g_ram + kPacket, 0, 104);
    const std::uint32_t arglen = static_cast<std::uint32_t>(std::strlen(arg));
    ps2::st32(kPacket, 104); ps2::st32(kPacket + 8, cid); ps2::st32(kPacket + 16, arglen); ps2::st32(kPacket + 20, mode);
    std::memcpy(ps2::g_ram + kPacket + 24, arg, arglen);
    sif::set_reg(0x80000000u, 0);                                // (the dest is SifGetReg(SIF_SYSREG_SUBADDR) below)
    const std::uint32_t dest = sif::get_reg(0x80000000u);
    sif::set_reg(4, kBootEnd);                                    // sceSifSetReg(SIF_REG_SMFLAG, BOOTEND)
    check(ee_dma(dest, 104) != 0, "the reset transfer is accepted");
    sif::set_reg(4, kSifInit);
    sif::set_reg(4, kCmdInit);
    sif::set_reg(0x80000002u, 0);                                // RPCINIT
    sif::set_reg(0x80000000u, 0);                                // SUBADDR
}
}
