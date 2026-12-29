#pragma once

// No game data: exercise the real SIFCMD imports through a synthetic IOP module.
#include "iop_module_fixture.hpp"
#include "iop/kernel.hpp"
#include "ps2/memory.hpp"

#include <cstdio>
#include <vector>

namespace {
int failed = 0;
void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}
}

int check_sif_commands(iop_fixture::Exports exports) {
    namespace iop = ps2::iop;
    namespace kernel = ps2::iop::kernel;
    iop::reset();
    const std::vector<unsigned> ordinals = exports == iop_fixture::Exports::dynamic
        ? std::vector<unsigned>{12, 13, 28, 29} : std::vector<unsigned>{12};
    const iop_fixture::Imports imports[]{{0, "sifcmd", ordinals}};
    const int id = iop::load_module_buffer(iop_fixture::module(0x80, 0x60, imports), "sifcmd-test.irx", "");
    check(id > 0, "synthetic IOP module loads");
    if (id <= 0) return 1;
    const auto base = kernel::modules().at(id).base;
    iop::run(8192); // finish the synthetic module's start thread
    constexpr std::uint32_t packet = 0x18000, payload = 0x18100, stack = 0x18200, dest = 0x100000;
    static int calls = 0;
    const auto callback = kernel::hle_stub([](iop::Cpu &c) {
        ++calls;
        check(c.r[4] == 0x12345678u, "callback receives its stack-passed user argument");
        check(kernel::in_interrupt(), "completion runs in interrupt context");
        check(ps2::ld32(dest) == 0xAABBCCDDu, "payload is copied before completion");
    });
    for (unsigned which = 0; which < ordinals.size(); ++which) {
        const auto opcode = iop::ram32(base + 20 + which * 8);
        check(opcode >> 26 == iop::kHleOpcode, "SIFCMD import links to its HLE handler");
        for (bool with_callback : {false, true}) {
            iop::Cpu c{};
            c.r[4] = 0x1234; c.r[5] = packet; c.r[6] = 16; c.r[7] = payload; c.r[29] = stack;
            iop::set_ram32(stack + 16, dest); iop::set_ram32(stack + 20, 4);
            iop::set_ram32(stack + 24, with_callback ? callback : 0);
            iop::set_ram32(stack + 28, 0x12345678u);
            iop::set_ram32(payload, 0xAABBCCDDu); ps2::st32(dest, 0);
            const int before = calls;
            iop::call_hle(c, opcode & 0x03FFFFFFu);
            check(c.r[2] != 0, "send returns a successful DMA identifier");
            check(ps2::ld32(dest) == 0xAABBCCDDu, "send copies the extra payload");
            check(calls == before, "completion is deferred until after send returns");
            iop::run(8192);
            const int expected = before + (ordinals[which] >= 28 && with_callback ? 1 : 0);
            check(calls == expected, "only Intr variants invoke a non-null callback");
            iop::run(8192);
            check(calls == expected, "completion runs exactly once");
        }
    }
    std::printf("SIFCMD completion: %d failed\n", failed);
    return failed ? 1 : 0;
}
