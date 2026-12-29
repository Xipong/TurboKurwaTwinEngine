#pragma once

#include "iop_reset_fixture.hpp"
#include "ps2/state.hpp"
#include <stdexcept>

namespace {
int check_boot_flags(const char *image) {
    iop::reset();
    iop::run(8192);
    check((sif::get_reg(4) & kAll) == kAll, "initial services ready");
    sif::set_reg(4, kAll);
    check((sif::get_reg(4) & kAll) == kAll, "an EE write outside a reset does not take the bits down (nothing would raise them)");

    // A transfer to zero is not enough: both the fixed fields and the
    // declared argument must belong to this DMA, not stale EE memory.
    ps2::st32(kPacket + 8, 0x80000003u);
    ps2::st32(kPacket + 16, 1);
    ps2::st32(kPacket + 24, 0);
    for (auto size : {16u, 24u}) {
        bool rejected = false;
        try {
            ee_dma(0, size);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        check(rejected == (size == 24),
              "only a complete header with a truncated argument may report a length error");
        check((sif::get_reg(4) & kAll) == kAll, "truncated reset cannot restart the IOP");
    }

    // Both ROM and image resets publish the installed endpoints before
    // returning. A second reset must not inherit a deadline from the first.
    const auto start = iop::kernel::now();
    for (const char *command : {image, "", image}) {
        ee_iop_reset(command);
        check((sif::get_reg(4) & kAll) == kAll, "boot flags ready on the first poll");
        check(iop::kernel::now() == start, "no virtual wait after synchronous boot");
    }

    bool rejected = false;
    try {
        ee_iop_reset("rom0:UDNL cdrom0:\\MODULES\\MISSING.IMG;1");
    } catch (const std::runtime_error &) { rejected = true; }
    check(rejected, "missing boot image cannot report a successful reboot");
    check((sif::get_reg(4) & kAll) == kAll, "failed admission leaves the previous services ready");

    sif::set_reg(1, kPacket);
    ps2::state::Writer out;
    sif::state(out);
    iop::reset(); // Reinstall host endpoints before restoring their state.
    ps2::state::Reader in(out.out.data(), out.out.size());
    sif::state(in);
    in.require_end();
    check(sif::get_reg(1) == kPacket && (sif::get_reg(4) & kAll) == kAll, "ready state survives restore");

    std::printf("IOP boot flags: %d failed\n", failed);
    return failed ? 1 : 0;
}
}  // namespace
