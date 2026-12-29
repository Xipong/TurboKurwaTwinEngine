// EE data DMA completes before SIF dispatch drops an unhandled command.
#include "iop_module_fixture.hpp"
#include "iop/kernel.hpp"
#include "iop/sif.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"

#include <cstdio>
#include <cstring>

namespace {
namespace iop = ps2::iop;
namespace sif = ps2::sif;

int failed = 0;
void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}

constexpr std::uint32_t kCid = 0x80000004u;
constexpr std::uint32_t kPacket = 0x00120000, kData = 0x00120100, kList = 0x00121000;  // EE memory: packet, its data, the DMA list
constexpr std::uint32_t kIopDest = 0x00030000;                                          // where the data goes in IOP memory
constexpr std::uint32_t kDataSize = 64;

// The EE sends command `cid` with kDataSize bytes of data for kIopDest, the two transfers ps2sdk's _SifSendCmd hands sceSifSetDma.
void ee_send(std::uint32_t cid, std::uint32_t fill) {
    std::memset(ps2::g_ram + kPacket, 0, 16);
    ps2::st32(kPacket, 16u | (kDataSize << 8)); ps2::st32(kPacket + 4, kIopDest); ps2::st32(kPacket + 8, cid); ps2::st32(kPacket + 12, 0);
    for (std::uint32_t i = 0; i < kDataSize; i += 4) ps2::st32(kData + i, fill + i);
    ps2::st32(kList, kData); ps2::st32(kList + 4, kIopDest); ps2::st32(kList + 8, kDataSize); ps2::st32(kList + 12, 0);
    ps2::st32(kList + 16, kPacket); ps2::st32(kList + 20, sif::get_reg(2)); ps2::st32(kList + 24, 16); ps2::st32(kList + 28, 0x44);
    check(sif::set_dma(kList, 2) != 0, "sceSifSetDma takes the two transfers");
}

bool data_arrived(std::uint32_t fill) {
    for (std::uint32_t i = 0; i < kDataSize; i += 4)
        if (iop::ram32(kIopDest + i) != fill + i) return false;
    return true;
}

void check_unhandled_command() {
    iop::reset();
    iop::run(8192);

    // No module handles 0x80000004: the data lands, the packet is dropped and counted, nothing else happens.
    const std::uint64_t before = sif::unhandled_commands(kCid);
    ee_send(kCid, 0x11110000u);
    check(data_arrived(0x11110000u), "the data sent with an unhandled command is in IOP memory");
    check(sif::unhandled_commands(kCid) == before + 1, "the unhandled command is counted");
    for (int i = 0; i < 100; ++i) ee_send(kCid, 0x22220000u + static_cast<std::uint32_t>(i) * 0x100u);
    check(data_arrived(0x22220000u + 99u * 0x100u), "every later data transfer lands too");
    check(sif::unhandled_commands(kCid) == before + 101, "every unhandled command is counted (the log says it once)");
    iop::run(8192);
}

int report_unhandled_command() {
    std::printf("SIF command with no handler: %d failed\n", failed);
    return failed ? 1 : 0;
}

} // namespace

int main() {
    namespace kernel = ps2::iop::kernel;
    check_unhandled_command();

    // The HLE sifcmd library also exposes sceSifAddCmdHandler.
    const std::uint64_t before = sif::unhandled_commands(kCid);
    const iop_fixture::Imports imports[]{{0, "sifcmd", {10, 11, 12, 13, 28, 29}}};
    const int id = iop::load_module_buffer(iop_fixture::module(0x80, 0x60, imports), "sifcmd-handler-test.irx", "");
    check(id > 0, "synthetic IOP module loads");
    if (id <= 0) return 1;
    const auto base = kernel::modules().at(id).base;
    iop::run(8192);
    const std::uint32_t add_handler = iop::ram32(base + 20);
    check(add_handler >> 26 == iop::kHleOpcode, "sceSifAddCmdHandler links to its HLE handler");
    static int calls = 0;
    static std::uint32_t seen_cid = 0, seen_dest = 0, seen_arg = 0;
    static bool data_first = false;
    const std::uint32_t handler = kernel::hle_stub([](iop::Cpu &c) {
        ++calls;
        data_first = data_arrived(0x33330000u);
        seen_cid = iop::ram32(c.r[4] + 8);
        seen_dest = iop::ram32(c.r[4] + 4);
        seen_arg = c.r[5];
    });
    iop::Cpu c{};
    c.r[4] = kCid; c.r[5] = handler; c.r[6] = 0xCAFEu; c.r[29] = 0x18200;
    iop::call_hle(c, add_handler & 0x03FFFFFFu);
    ee_send(kCid, 0x33330000u);
    check(calls == 1, "a registered handler receives the command once");
    check(seen_cid == kCid && seen_dest == kIopDest, "the handler sees the packet header");
    check(seen_arg == 0xCAFEu, "the handler gets the argument it was registered with");
    check(data_first, "the data is in IOP memory when the handler runs");
    check(sif::unhandled_commands(kCid) == before, "a handled command is not counted as unhandled");

    ps2::state::Writer saved;
    sif::state(saved);
    c.r[4] = kCid;
    iop::call_hle(c, iop::ram32(base + 28) & 0x03FFFFFFu); // sceSifRemoveCmdHandler
    ee_send(kCid, 0x44440000u);
    check(calls == 1 && sif::unhandled_commands(kCid) == before + 1, "removal stops the handler");
    ps2::state::Reader restore(saved.out.data(), saved.out.size());
    sif::state(restore);
    restore.require_end();
    ee_send(kCid, 0x33330000u);
    check(calls == 2 && data_first && seen_arg == 0xCAFEu, "restoring reinstates the registered handler");

    // Both SendCmdIntr imports submit first and dispatch their callbacks
    // through the IOP event queue. A rejected packet never owns a callback.
    static unsigned completed = 0;
    const auto callback = kernel::hle_stub([](iop::Cpu &cpu) {
        ++completed;
        check(kernel::in_interrupt() && cpu.r[4] == 0x1234, "command callback context and data");
    });
    const auto send = [&](unsigned index, unsigned size) {
        iop::Cpu cpu{};
        cpu.r[4] = kCid;
        cpu.r[5] = 0x18000;
        cpu.r[6] = size;
        cpu.r[29] = 0x18200;
        iop::set_ram32(cpu.r[29] + 16, 0);
        iop::set_ram32(cpu.r[29] + 20, 0);
        iop::set_ram32(cpu.r[29] + 24, callback);
        iop::set_ram32(cpu.r[29] + 28, 0x1234);
        iop::call_hle(cpu, iop::ram32(base + 20 + index * 8) & 0x03FFFFFFu);
        return cpu.r[2];
    };
    check(send(4, 16) && send(5, 16), "normal and interrupt variants accept the header");
    check(!send(4, 15) && !completed, "short packet rejected without reentrant completion");
    iop::run(iop::kClockDivider);
    check(completed == 2, "each accepted command completes at the first IOP dispatch");
    iop::run(8192);
    check(completed == 2, "no late or duplicate command completion");
    return report_unhandled_command();
}
