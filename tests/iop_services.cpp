// Exercise imported calls from the same synthetic module on each media adapter.
#include "iop_module_fixture.hpp"
#include "iop/io.hpp"
#include "iop/kernel.hpp"
#include "ps2/state.hpp"

#include <cstdio>
#include <map>
#include <stdexcept>

namespace iop = ps2::iop;
namespace kernel = iop::kernel;

int main() {
    const auto check = [](bool ok, const char *why) {
        if (!ok) throw std::runtime_error(why);
    };
    const iop_fixture::Imports imports[]{
        {0x000, "timrman", {4, 7, 8, 9, 10, 11, 16}},
        {0x080, "ioman", {7, 20, 21}},
        {0x100, "thmsgbx", {4, 6, 9}},
        {0x180, "sysmem", {6}},
    };
    iop::reset();
    const auto id = iop::link_module(iop_fixture::module(0x200, 0x1e0, imports), "services.irx");
    check(id > 0, "cannot link synthetic IRX");
    const auto base = kernel::modules().at(id).base;
    std::map<kernel::Import, std::uint32_t> handlers;
    for (const auto &table : imports) {
        auto address = base + table.offset + 20;
        for (auto ordinal : table.ordinals) {
            const auto code = iop::ram32(address);
            check(code >> 26 == iop::kHleOpcode, "missing IOP import");
            handlers[{std::string(table.library), ordinal}] = code & 0x03ffffffu;
            address += 8;
        }
    }
    const auto call = [&](const char *name, unsigned ordinal, std::uint32_t a = 0,
                          std::uint32_t b = 0, std::uint32_t c = 0) {
        iop::Cpu cpu{};
        cpu.r[4] = a; cpu.r[5] = b; cpu.r[6] = c;
        iop::call_hle(cpu, handlers.at({name, ordinal}));
        return cpu.r[2];
    };
    check(call("sysmem", 6) == iop::kRamSize, "QueryMemSize");
    check(call("ioman", 7, 99, 0, 4) == std::uint32_t(-9), "invalid write must report EBADF");
    constexpr unsigned device = 0x170000, name = device + 32, result = name + 16;
    std::memcpy(iop::ram_ptr(name), "fixture", 8);
    iop::set_ram32(device, name);
    iop::set_ram32(device + 16, 0);
    check(call("ioman", 20, device) == 0, "AddDrv");
    const auto mailbox = call("thmsgbx", 4, device + 8);
    check(call("thmsgbx", 6, mailbox, name) == 0, "SendMbx");

    const auto timer = call("timrman", 4, 1, 16, 2);
    const auto other = call("timrman", 4, 1, 32, 1);
    check(call("timrman", 16, timer) == 4 && call("timrman", 16, other) == 14, "distinct timer IRQs");
    call("timrman", 11, timer, 12);
    call("timrman", 7, timer, 0x10);
    iop::run(32 * iop::kClockDivider);
    check(call("timrman", 10, timer) == 16, "mode and counter must use the same prescaler");
    call("timrman", 9, other, 900);

    ps2::state::Writer saved;
    kernel::libs_state(saved);
    iop::io::state(saved);
    check(call("timrman", 8, timer) == 0x810, "compare flag raised");
    call("timrman", 9, other, 0);
    check(call("ioman", 21, name) == 0, "DelDrv");
    check(call("thmsgbx", 9, result, mailbox) == 0, "PollMbx");
    iop::set_ram32(result, 0);

    ps2::state::Reader restore(saved.out.data(), saved.out.size());
    kernel::libs_state(restore);
    iop::io::state(restore);
    restore.require_end();
    check(call("timrman", 8, timer) == 0x810 && call("timrman", 8, timer) == 0x10, "restore compare flag once");
    check(call("timrman", 8, other) == 0 && call("timrman", 10, other) == 900, "independent timer");
    check(call("ioman", 21, name) == 0 && call("ioman", 21, name) == std::uint32_t(-1), "driver restored once");
    check(call("thmsgbx", 9, result, mailbox) == 0 && iop::ram32(result) == name, "mailbox payload restored");
    check(call("thmsgbx", 9, result, mailbox) == std::uint32_t(-424), "empty mailbox");
    std::puts("IOP services: timers, drivers and mailbox restored");
}
