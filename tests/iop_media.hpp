#pragma once

// Synthetic modload #9 and cdvdman #44 regressions (issue 59).
// Rules from ps2sdk (AFL-2.0): iop/system/modload/src/{exports.tab,modload.c} and iop/cdvd/cdvdman/src/{exports.tab,cdvdman.c}.
// #9 links the module image that lies in IOP memory and gives back its id; it does not start it. #44 is the number of bytes of the
// running sceCdRead that have arrived, 0 when no read runs.
#include "iop_module_fixture.hpp"
#include "file_rpc.hpp"
#include <algorithm>
#include "iop/iop.hpp"
#include "iop/kernel.hpp"
#include "ps2/disc.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <vector>

namespace iop_media {
namespace iop = ps2::iop;
namespace kernel = ps2::iop::kernel;
constexpr std::uint32_t kIop = iop::kRamSize;

inline int failed = 0, checks = 0;
inline void check(bool ok, const char *message) {
    ++checks;
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}

// The marker distinguishes linking from starting the module.
inline std::vector<std::uint8_t> module(std::span<const iop_fixture::Imports> libraries,
                                 std::uint32_t marker_at, std::uint32_t marker_value) {
    auto elf = iop_fixture::module(0x700, 0x6E0, libraries);
    const auto put = [&](std::size_t at, auto value) { std::memcpy(&elf.at(at), &value, sizeof value); };
    const std::size_t start = 0x100 + 0x6E0;
    put(start, 0x34080000u | marker_at);                       // ori t0, zero, marker_at
    put(start + 4, 0x3C090000u | (marker_value >> 16));        // lui t1, hi
    put(start + 8, 0x35290000u | (marker_value & 0xFFFFu));    // ori t1, t1, lo
    put(start + 12, 0x03E00008u);                              // jr ra
    put(start + 16, 0xAD090000u);                              // sw t1, 0(t0)   (in the delay slot)
    return elf;
}

inline std::map<std::string, std::map<unsigned, std::uint32_t>> g_hle;

inline std::uint32_t call(const char *library, unsigned index, std::vector<std::uint32_t> args) {
    iop::Cpu c{};
    c.r[29] = 0x1F0000;
    for (std::size_t i = 0; i < args.size() && i < 4; ++i) c.r[4 + i] = args[i];
    iop::call_hle(c, g_hle.at(library).at(index));
    return c.r[2];
}

inline std::int32_t sign(std::uint32_t v) { return static_cast<std::int32_t>(v); }

inline void put_module(std::uint32_t at, const std::vector<std::uint8_t> &elf) { std::memcpy(iop::g_ram + at, elf.data(), elf.size()); }


inline void module_checkpoint(int id) {
    ps2::state::Writer snapshot;
    kernel::state(snapshot);
    auto restore = [](const auto &bytes) {
        ps2::state::Reader reader(bytes.data(), bytes.size());
        kernel::state(reader);
        reader.require_end();
    };

    // Fail while reading the second module. Neither a partial module table
    // nor a path from the rejected snapshot may reach the next StartModule.
    auto broken = snapshot.out;
    constexpr char path[] = "buffer";
    const auto at = std::search(broken.begin(), broken.end(), path, path + sizeof(path) - 1);
    check(at != broken.end(), "kernel checkpoint contains the guest launch path");
    if (at != broken.end()) {
        *at = 0;
        bool rejected = false;
        try { restore(broken); } catch (const std::runtime_error &) { rejected = true; }
        check(rejected && kernel::modules().at(id).path == path, "rejected path leaves the module table intact");
    }
    restore(snapshot.out);
    check(kernel::modules().at(id).name == "embedded", "IRX lookup name survives restore");
}

inline bool modules() {
    iop::reset();
    const iop_fixture::Imports libs[]{{0, "modload", {9, 10, 22}}, {0x100, "cdvdman", {6, 28, 44}}};
    const int caller = iop::load_module_buffer(module(libs, 0x7F0, 0xCAFE0001u), "iop-media.irx", "");
    check(caller > 0, "synthetic IOP module loads");
    if (caller <= 0) return false;
    const std::uint32_t base = kernel::modules().at(caller).base;
    for (const auto &table : libs)
        for (std::size_t i = 0; i < table.ordinals.size(); ++i) {
            const std::uint32_t op = iop::ram32(base + static_cast<std::uint32_t>(table.offset + 0x14 + i * 8));
            check(op >> 26 == iop::kHleOpcode, "import links to an HLE function");
            g_hle[std::string(table.library)][table.ordinals[i]] = op & 0x03FFFFFFu;
        }
    iop::run(8192);
    check(iop::ram32(0x7F0) == 0xCAFE0001u, "the test module's own start routine ran (the marker works)");

    // ---- modload #9 LoadModuleBufferAddress ----
    constexpr std::uint32_t kBuffer = 0x180000, kMarker = 0x7F4;
    auto image = module({}, kMarker, 0x600D0001u);
    std::memcpy(image.data() + 0x80 + 26, "embedded", 9); // .iopmod name, distinct from argv[0]
    put_module(kBuffer, image);
    const std::size_t before = kernel::modules().size();
    const std::int32_t id = sign(call("modload", 9, {kBuffer, 0, 0}));
    check(id > 0 && kernel::modules().count(id) == 1, "#9 links the module in the buffer and returns its id");
    check(kernel::modules().size() == before + 1, "#9 adds exactly one module");
    iop::run(2'000'000);
    check(iop::ram32(kMarker) == 0, "#9 does not start the module");
    module_checkpoint(id);
    const bool started = iop::start_module(id, "", {});
    check(started, "StartModule can run the module #9 linked");
    if (!started) return false;
    const auto argv = kernel::thread(kernel::thread_ids().back())->context.r[5];
    check(iop::ram_string(iop::ram32(argv)) == "buffer", "restored argv[0] keeps the guest launch path");
    iop::run(2'000'000);
    check(iop::ram32(kMarker) == 0x600D0001u, "the linked module starts and runs its code");

    // #10 is #9 with no destination: same result kind, a module of its own each time
    const std::int32_t id10 = sign(call("modload", 10, {kBuffer}));
    check(id10 > 0 && id10 != id, "#10 links the same buffer as a new module");
    // a destination block and offset are accepted (and not honoured, see libs.cpp)
    const std::int32_t with_addr = sign(call("modload", 9, {kBuffer, 0x1A0000, 0x20}));
    check(with_addr > 0 && with_addr != id && with_addr != id10, "#9 with a destination still links the module");
    // refused buffers give an error code, not a module id
    std::memset(iop::g_ram + 0x1C0000, 0x11, 0x100);
    check(sign(call("modload", 9, {0x1C0000, 0, 0})) < 0, "#9 refuses a buffer that is not an IOP module");
    check(sign(call("modload", 9, {0x1C0000 + 0x20000000u, 0, 0})) < 0, "#9 refuses a buffer that is not an IOP module (uncached alias)");
    check(sign(call("modload", 9, {kIop + 0x100, 0, 0})) < 0, "#9 refuses an address past the end of memory");
    check(kernel::modules().size() == before + 3, "refused buffers add no module");

    return true;
}

inline std::vector<std::uint8_t> payload() {
    std::vector<std::uint8_t> bytes(2 * ps2::disc::kSector, 0xD5);
    std::fill_n(bytes.begin(), ps2::disc::kSector, 0x2A);
    return bytes;
}

// The media fixture supplies the latency of this two-sector transfer
// independently of the drive code. Both IOP and RPC must honor the same edge.
inline void read_pair(std::uint32_t lsn, const std::vector<std::uint8_t> &expected, std::uint64_t ticks) {
    const auto advance = [](std::uint64_t cycles) { iop::run(cycles * iop::kClockDivider); };
    constexpr std::uint32_t dst = 0x10000;
    std::memset(iop::g_ram + dst, 0, expected.size());
    check(call("cdvdman", 6, {lsn, 2, dst, 0}) == 1, "IOP read admitted");
    check(call("cdvdman", 28, {}) == 6 && iop::ram32(dst) == 0, "data not visible during issue");
    advance(ticks);
    check(call("cdvdman", 28, {}) == 6 && iop::ram32(dst) == 0, "IOP holds data until completion dispatch");
    advance(1);
    check(call("cdvdman", 28, {}) == 0x0A && std::equal(expected.begin(), expected.end(), iop::g_ram + dst),
          "IOP publishes the two sectors together at the expected tick");
    constexpr std::uint32_t ee = 0x110000;
    const std::uint32_t args[]{lsn, 2, ee, 0, 0};
    std::memset(ps2::g_ram + ee, 0, expected.size());
    file_rpc::call_word(0x80000595u, 1, args, sizeof args, 0);
    advance(ticks);
    check(ps2::ld32(ee) == 0, "RPC holds data until completion dispatch");
    advance(1);
    check(std::equal(expected.begin(), expected.end(), ps2::g_ram + ee),
          "RPC publishes the two sectors together at the same tick as IOP");
}

inline int result() {
    std::printf("IOP media: %d of %d checks failed\n", failed, checks);
    return failed ? 1 : 0;
}
} // namespace iop_media
