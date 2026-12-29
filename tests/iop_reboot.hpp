#pragma once

// Reboot with a queued SIF packet. Only the new module may publish after the handshake.
#include "iop_reset_fixture.hpp"
#include "iop_module_fixture.hpp"

namespace {
constexpr std::uint32_t kRecv1 = 0x00100000, kRecv2 = 0x00110000;                       // the EE's receive buffers (before and after)
constexpr std::uint32_t kIopPacket = 0x18000, kStack = 0x18200;                         // IOP memory for the synthetic sender

// The IOP module sends a 16-byte command `cid` to the EE (sceSifSendCmd, import 0 of the module at `base`).
bool iop_sends(std::uint32_t base, std::uint32_t cid) {
    iop::Cpu c{};
    c.r[4] = cid; c.r[5] = kIopPacket; c.r[6] = 16; c.r[7] = 0; c.r[29] = kStack;
    iop::set_ram32(kStack + 16, 0); iop::set_ram32(kStack + 20, 0); iop::set_ram32(kStack + 24, 0); iop::set_ram32(kStack + 28, 0);
    iop::call_hle(c, iop::ram32(base + 20) & 0x03FFFFFFu);
    return c.r[2] != 0;
}

// sceSifInitCmd's last step: SIF command 0x80000002 (opt 0) tells the IOP where the EE receives (sifcmd.c).
void ee_init_cmd(std::uint32_t receive) {
    std::uint32_t polls = 0;
    while (!(sif::get_reg(4) & kCmdInit) && polls++ < 1000) iop::run(1000);      // while (!(SMFLAG & CMDINIT))
    check(polls < 1000, "SMFLAG shows the IOP's command layer (CMDINIT)");
    std::memset(ps2::g_ram + kPacket, 0, 32);
    ps2::st32(kPacket, 32); ps2::st32(kPacket + 8, 0x80000002u); ps2::st32(kPacket + 12, 0); ps2::st32(kPacket + 16, receive);
    check(ee_dma(sif::get_reg(2), 32) != 0, "INIT_CMD is accepted (SIF_REG_SUBADDR)");
}

int run_reboot(const std::vector<unsigned> &commands, auto reset) {
    const iop_fixture::Imports imports[]{{0, "sifcmd", commands}};
    const auto module = iop_fixture::module(0x80, 0x60, imports);
    iop::reset();
    const std::size_t base_threads = kernel::thread_count();

    // --- 1. the console is up: the EE has told the IOP where it receives, a game module is loaded and talks to the EE
    ee_init_cmd(kRecv1);
    int id = iop::load_module_buffer(module, "game.irx", "");
    check(id > 0, "synthetic game module loads");
    if (id <= 0) return 1;
    std::uint32_t base = kernel::modules().at(id).base;
    iop::run(8192);
    ps2::st32(kRecv1, 0); ps2::st32(kRecv1 + 8, 0);
    check(iop_sends(base, 0xAAAA0001u), "the module sends a command");
    check(ps2::ld32(kRecv1 + 8) == 0xAAAA0001u, "it arrives in the EE's receive buffer");
    // The EE has not yet run its interrupt handler for it (that is where a game is when it starts the reset) and the module sends again.
    check(iop_sends(base, 0xAAAA0002u), "the module sends a second command");
    check(ps2::ld32(kRecv1 + 8) == 0xAAAA0001u, "the second waits for the EE (the first is not acknowledged)");

    // --- 2. a command that is not a reset, sent to address 0, does not touch the IOP
    ee_iop_reset("", 0, 0x80000001u);
    check(kernel::modules().count(id) == 1, "a command other than 0x80000003 sent to address 0 leaves the modules alone");

    reset(id);
    check((sif::get_reg(4) & kAll) == kAll, "SIFINIT, CMDINIT and BOOTEND are up after reset");
    check(kernel::modules().empty(), "the game's modules are gone");
    check(kernel::thread_count() == base_threads, "the game's threads are gone");
    check(kernel::thread_ids().size() == base_threads, "no stale thread ids after reset");
    ee_init_cmd(kRecv2);                                                     // sceSifInitRpc -> sceSifInitCmd after the reboot
    ps2::st32(kRecv2, 0); ps2::st32(kRecv2 + 8, 0);

    // The game loads its modules again; what the old IOP had queued is gone and the new IOP can talk to the EE
    id = iop::load_module_buffer(module, "game.irx", "");
    check(id > 0, "the module loads again after the reset");
    if (id <= 0) return 1;
    base = kernel::modules().at(id).base;
    iop::run(8192);
    check(iop_sends(base, 0xBBBB0003u), "the new module sends a command");
    check(ps2::ld32(kRecv2 + 8) == 0xBBBB0003u, "it reaches the EE's new receive buffer at once (nothing of the old IOP is in front of it)");
    sif::packet_processed();                                                  // iSifSetDChain at the end of the EE's interrupt handler
    iop::run(8192);
    check(ps2::ld32(kRecv2 + 8) == 0xBBBB0003u, "the old IOP's second command never arrives");

    std::printf("IOP reset: %d failed\n", failed);
    return failed ? 1 : 0;
}
}  // namespace
