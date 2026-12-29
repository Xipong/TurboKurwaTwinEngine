#pragma once

#include "iop_reset_fixture.hpp"
#include "ps2/state.hpp"
#include <stdexcept>

namespace {
enum class InvalidLength { ignore, reject };

void check_boot_flags(InvalidLength expected) {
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
        check(rejected == (size == 24 && expected == InvalidLength::reject),
              "only a complete header with a truncated argument may report a length error");
        check((sif::get_reg(4) & kAll) == kAll, "truncated reset cannot restart the IOP");
    }
}

// The vendor library's wait: 1 while BOOTEND is up.
int vendor_sync() { return (sif::get_reg(4) & kBootEnd) ? 1 : 0; }

inline void reset_and_wait(const char *arg, const char *what) {
    char text[160];
    check((sif::get_reg(4) & kAll) == kAll, "the IOP is up before the reset");
    ee_iop_reset(arg);
    std::snprintf(text, sizeof text, "%s: SIFINIT, CMDINIT and BOOTEND are down right after the reset command", what);
    check((sif::get_reg(4) & kAll) == 0, text);
    std::snprintf(text, sizeof text, "%s: the vendor wait `while (f())` ends at its first poll", what);
    check(vendor_sync() == 0, text);
    std::uint32_t polls = 0;
    while (!(sif::get_reg(4) & kBootEnd) && polls++ < 1000) iop::run(1000);   // while (!SifIopSync())
    std::snprintf(text, sizeof text, "%s: BOOTEND comes back after the boot time", what);
    check(polls > 0 && polls < 1000, text);
    std::snprintf(text, sizeof text, "%s: SIFINIT, CMDINIT and BOOTEND are all up again", what);
    check((sif::get_reg(4) & kAll) == kAll, text);
}

int check_restored_flags(auto before_load) {
    sif::set_reg(1, kPacket);
    ps2::state::Writer out;
    sif::state(out);
    before_load();
    ps2::state::Reader in(out.out.data(), out.out.size());
    sif::state(in);
    in.require_end();
    check(sif::get_reg(1) == kPacket && (sif::get_reg(4) & kAll) == kAll, "ready state survives restore");

    std::printf("IOP boot flags: %d failed\n", failed);
    return failed ? 1 : 0;
}
}  // namespace
