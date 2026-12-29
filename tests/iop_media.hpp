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
    const iop_fixture::Imports libs[]{
        {0, "modload", {9, 10, 22}},
        {0x100, "cdvdman", {6, 11, 28, 44, 56, 57, 58, 59, 60, 61}},
        {0x200, "thbase", {18}},
    };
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

// Exercise the real N server and the same section order as a machine load.
// Both EE packets use the same guest rpc_id. Only their host handles differ.
inline void checkpoint_reads() {
    const auto jobs = kernel::scheduled_cdvd_calls();
    check(jobs.size() == 2, "one EE and one IOP transfer await their replies");
    if (jobs.size() != 2) return;
    ps2::state::Writer saved;
    kernel::state(saved);
    ps2::sif::state(saved);
    auto load = [](const auto &bytes) {
        ps2::state::Reader r(bytes.data(), bytes.size());
        kernel::state(r);
        ps2::sif::state(r);
        r.require_end();
    };
    auto reject = [&](kernel::Job first, kernel::Job second, const char *why) {
        auto broken = saved.out;
        // Locate both original records before replacing either one.
        auto locate = [&](const kernel::Job &job) {
            const auto *p = reinterpret_cast<const std::uint8_t *>(&job);
            return std::search(broken.begin(), broken.end(), p, p + sizeof job);
        };
        const auto a = locate(jobs[0]), b = locate(jobs[1]);
        if (a == broken.end() || b == broken.end()) return check(false, "missing job in kernel snapshot");
        std::memcpy(&*a, &first, sizeof first);
        std::memcpy(&*b, &second, sizeof second);
        bool rejected = false;
        try { load(broken); } catch (const std::runtime_error &) { rejected = true; }
        check(rejected, why);
    };
    auto a = jobs[0], b = jobs[1];
    a.rpc = 0;
    reject(a, b, "a pending CDVD job cannot lack a reply handle");
    a.rpc = 0xFFFF1234;
    reject(a, b, "a pending CDVD job cannot name an absent call");
    reject(b, b, "even two reads of the same kind cannot share a reply");
    a = jobs[0];
    std::swap(a.rpc, b.rpc);
    reject(a, b, "a valid handle cannot be borrowed from another method");
    load(saved.out);
}

inline void direct_stream(std::uint32_t lsn, const std::vector<std::uint8_t> &expected, std::uint64_t ticks) {
    constexpr std::uint32_t dst = 0x120000, error = dst - 4;
    const auto advance = [](std::uint64_t n) { iop::run(n * iop::kClockDivider); };
    const auto poll = [] { return call("cdvdman", 57, {2, dst, 0, error}); };
    std::memset(iop::g_ram + dst, 0, expected.size());
    iop::set_ram32(error, 0xffffffffu);
    check(call("cdvdman", 56, {8, 2, 0x160000}) == 1 && !poll(), "unstarted direct stream has no bytes");
    check(call("cdvdman", 59, {lsn}) == 1, "start direct stream");
    if (ticks) {
        advance(ticks - 1);
        check(!poll() && !iop::ram32(error) && !iop::ram32(dst), "poll just before deadline leaves destination and cursor alone");
        advance(1);
    }
    check(poll() == 2 && std::equal(expected.begin(), expected.end(), iop::g_ram + dst),
          "poll sees both sectors at the medium deadline");
    check(call("cdvdman", 61, {}) && !poll(), "stopped direct stream cannot deliver data");
    if (!ticks) return;

    // Execute the import on an actual IOP thread. A stopped waiter and its
    // pending retry must not consume the next stream, even on the same thread.
    constexpr std::uint32_t entry = 0x150000;
    iop::set_ram32(entry, (std::uint32_t{iop::kHleOpcode} << 26) | g_hle.at("cdvdman").at(57));
    const auto id = kernel::create_thread(entry, 0x1000, 20, 0, 0, 0);
    if (id <= 0) return check(false, "create direct stream waiter");
    const auto begin = [&] {
        std::memset(iop::g_ram + dst, 0, expected.size());
        call("cdvdman", 59, {lsn});
        kernel::start_thread(id, 2, dst);
        kernel::thread(id)->context.r[6] = 1;
        advance(8);
        check(kernel::thread(id)->waiting() && !iop::ram32(dst), "blocking read sleeps without early publication");
    };
    begin();
    call("cdvdman", 61, {});
    advance(8);
    check(!kernel::thread(id)->waiting() && !iop::ram32(dst), "stop releases the blocked reader with no data");
    begin();
    ps2::state::Writer snapshot;
    iop::state(snapshot);
    const auto finish = [&] {
        advance(ticks - 8);
        check(kernel::thread(id)->waiting() && !iop::ram32(dst), "canceled work cannot complete a reissued read");
        advance(8);
        check(!kernel::thread(id)->waiting() && kernel::thread(id)->context.r[2] == 2 &&
              std::equal(expected.begin(), expected.end(), iop::g_ram + dst),
              "thread wakes with the number of sectors actually transferred");
    };
    finish();
    ps2::state::Reader restore(snapshot.out.data(), snapshot.out.size());
    iop::state(restore);
    restore.require_end();
    finish();

    // Release a sceCdSync waiter and put it back to sleep on the stream.
    // The raw read completes first. Only the other sync waiter may resume.
    constexpr auto sync = entry + 0x40, raw = dst + 0x4000;
    iop::set_ram32(sync, (std::uint32_t{iop::kHleOpcode} << 26) | g_hle.at("cdvdman").at(11));
    const auto peer = kernel::create_thread(sync, 0x1000, 20, 0, 0, 0);
    if (peer <= 0) return check(false, "create second sync waiter");
    check(call("cdvdman", 6, {lsn, 2, raw}) == 1, "start concurrent raw read");
    kernel::thread(id)->entry = sync;
    kernel::start_thread(id, 0);
    kernel::start_thread(peer, 0);
    advance(8);
    check(kernel::thread(id)->waiting() && kernel::thread(peer)->waiting(), "both callers wait for raw read");
    check(call("thbase", 18, {static_cast<std::uint32_t>(id)}) == 0, "release the first sync waiter");
    advance(8);
    kernel::thread(id)->entry = entry;
    begin();
    ps2::state::Writer overlap;
    iop::state(overlap);
    const auto complete_both = [&] {
        advance(ticks - 20);
        check(!kernel::thread(peer)->waiting() && !kernel::thread(peer)->context.r[2] &&
              std::equal(expected.begin(), expected.end(), iop::g_ram + raw),
              "raw completion still reaches its remaining sync waiter");
        check(kernel::thread(id)->waiting() && !iop::ram32(dst), "old sync cannot wake a later stream read");
        advance(20);
        check(!kernel::thread(id)->waiting() && kernel::thread(id)->context.r[2] == 2 &&
              std::equal(expected.begin(), expected.end(), iop::g_ram + dst),
              "only the stream job delivers and releases the reader");
    };
    complete_both();
    ps2::state::Reader reload(overlap.out.data(), overlap.out.size());
    iop::state(reload);
    reload.require_end();
    complete_both();
    check(kernel::delete_thread(peer), "remaining sync waiter exits");
    check(kernel::delete_thread(id), "completed stream waiter exits");
    call("cdvdman", 61, {});
}

// The media fixture supplies the latency of this two-sector transfer
// independently of the drive code. Both IOP and RPC must honor the same edge.
inline void read_pair(std::uint32_t lsn, const std::vector<std::uint8_t> &expected, std::uint64_t ticks) {
    const auto advance = [](std::uint64_t cycles) { iop::run(cycles * iop::kClockDivider); };
    direct_stream(lsn, expected, ticks);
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
    std::memset(iop::g_ram + dst, 0, expected.size());
    file_rpc::call_word(0x80000595u, 1, args, sizeof args, 0);
    const std::uint32_t iop_args[]{lsn, 2, dst, 0, 0};
    file_rpc::call_word(0x80000595u, 0x0D, iop_args, sizeof iop_args, 0);
    checkpoint_reads();
    advance(ticks);
    check(ps2::ld32(ee) == 0 && !iop::ram32(dst), "both restored RPCs hold data until completion dispatch");
    advance(1);
    check(std::equal(expected.begin(), expected.end(), ps2::g_ram + ee) &&
          std::equal(expected.begin(), expected.end(), iop::g_ram + dst),
          "both restored RPCs publish at the same tick as the direct read");
}

inline int result() {
    std::printf("IOP media: %d of %d checks failed\n", failed, checks);
    return failed ? 1 : 0;
}
} // namespace iop_media
