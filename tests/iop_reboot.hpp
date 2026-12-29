#pragma once

// Reboot with a queued SIF packet. Only the new module may publish after the handshake.
#include "iop_reset_fixture.hpp"
#include "iop_module_fixture.hpp"
#include "iop/iop_hw.hpp"
#include "iop/sio2.hpp"
#include "ps2/sio2_ports.hpp"
#include "ps2/state_stream.hpp"
#include <stdexcept>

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

// Reboot with a queued PIO reply and pending SIO2 input/output DMA (channels 11 and 12).
void reboot_with_sio_dma() {
    namespace hw = iop::hw;
    namespace sio = iop::sio2;
    constexpr std::uint32_t send3 = 0x1F808200, ctrl = 0x1F808268, dicr2 = 0x1F801574;
    constexpr std::uint32_t descriptor = 1u | (5u << 8) | (9u << 18); // second pad
    constexpr std::uint32_t old_src = 0x50000, old_dst = 0x50010, src = 0x50020, dst = 0x50030;
    auto arm = [](std::uint32_t in, std::uint32_t out) {
        hw::write(0x1F801540, in, 4);
        hw::write(0x1F801544, 0x10002, 4);
        hw::write(0x1F801548, 0x01000201, 4);
        hw::write(0x1F801550, out, 4);
        hw::write(0x1F801554, 0x10003, 4);
        hw::write(0x1F801558, 0x01000200, 4);
    };
    constexpr sio::Sample pad{.buttons = 0x4000, .axes = {17, 34, 51, 68}, .connected = true};
    sio::publish(1, pad);
    sio::drive_motors(1, true, 23);
    hw::write(send3, descriptor, 4);
    for (unsigned byte : {1u, 0x44u, 0u, 1u, 3u}) hw::write(0x1F808260, byte, 1); // analog
    iop::set_ram32(old_src, 0x4401); // pending switch back to digital
    iop::set_ram32(old_src + 4, 3);
    iop::set_ram32(old_dst, 0xDEADC0DE);
    arm(old_src, old_dst);

    ee_iop_reset("");
    check(sio::sample(1) == pad && sio::rumble(1) == 0x1701, "pad stays connected across reboot");
    check(hw::read(send3, 4) == 0, "SIO2 descriptors reset");
    hw::write(send3, descriptor, 4);
    hw::write(ctrl, 1, 4);
    check(iop::ram32(old_dst) == 0xDEADC0DE, "reboot cancels pending SIO2 DMA");

    iop::set_ram32(src, 0x4201); // poll the same analog pad through fresh DMA
    iop::set_ram32(src + 4, 0);
    arm(src, dst);
    hw::write(ctrl, 1, 4);
    check((hw::read(dicr2, 4) & 0x30000000) == 0x30000000, "both fresh SIO2 channels complete");
    check(iop::ram32(dst) == 0xFF5A73FF && iop::ram32(dst + 4) == 0x332211BF && (iop::ram32(dst + 8) & 0xFF) == 68,
          "fresh poll returns the analog pad and no pre-reboot data");

    // Cancel one channel after arming but before CTRL starts the exchange.
    // The other channel must still complete after restoring both owners.
    for (bool stop_input : {true, false}) {
        hw::write(ctrl, 0xC, 4);
        hw::write(dicr2, 0x30000000, 4);
        iop::set_ram32(dst, 0xDEADC0DE);
        arm(src, dst);
        if (stop_input) hw::write(0x1F80154B, 0, 1); // STR byte of CH11
        else hw::write(0x1F801558, 0, 4);            // CH12
        ps2::state::Writer saved;
        hw::state(saved);
        sio::state(saved);
        arm(src, dst);
        ps2::state::Reader reload(saved.out.data(), saved.out.size());
        hw::state(reload);
        sio::state(reload);
        reload.require_end();
        hw::write(ctrl, 1, 4);
        check(iop::ram32(dst) == 0xDEADC0DE, "cancelled SIO2 transfer cannot write RAM after restore");
        check((hw::read(dicr2, 4) & 0x30000000u) == (stop_input ? 0x20000000u : 0x10000000u),
              "only the active SIO2 channel raises DMA completion");
        if (!stop_input) {
            hw::read(0x1F808264, 1);
            check(hw::read(0x1F808264, 1) == 0x73, "stopping output leaves the input reply for PIO");
        }
    }
}

int run_reboot(const char *image) {
    const iop_fixture::Imports imports[]{{0, "sifcmd", {12, 13, 28, 29}}};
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

    bool rejected = false;
    try {
        ee_iop_reset("rom0:UDNL cdrom0:\\NFSUNDER\\IOPRP271.IMG;1");
    } catch (const std::runtime_error &) { rejected = true; }
    check(rejected && kernel::modules().count(id) == 1, "an unavailable image leaves loaded modules alone");

    ee_iop_reset(image);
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

    reboot_with_sio_dma();
    check((sif::get_reg(4) & kAll) == kAll && kernel::modules().empty(), "an empty reset starts a fresh ROM session");

    std::printf("IOP reset: %d failed\n", failed);
    return failed ? 1 : 0;
}
}  // namespace
