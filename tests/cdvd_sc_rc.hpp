#pragma once

// A synthetic IRX imports the CDVD status and clock commands by ordinal.
// Some drive profiles also expose the raw clock entry point (sceCdRC).
#include "iop_module_fixture.hpp"
#include "ee/hw.hpp"
#include "iop/kernel.hpp"
#include "ps2/memory.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace cdvd_clock {
namespace iop = ps2::iop;
namespace kernel = ps2::iop::kernel;
namespace hw = ps2::hw;

inline int failed = 0;
inline void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}

constexpr std::uint32_t kStack = 0x18400, kParam = 0x18100, kClock = 0x18200;

enum class Imports { clock, clock_and_rc };

inline std::vector<std::uint8_t> module(Imports profile) {
    iop_fixture::Imports imports[]{{0, "cdvdman", {8, 24, 50}}};
    if (profile == Imports::clock_and_rc) imports[0].ordinals.push_back(51);
    return iop_fixture::module(0xA0, 0x80, imports);
}

inline std::uint32_t g_base = 0;
inline std::uint32_t import(std::uint32_t offset) { return iop::ram32(g_base + offset) & 0x03FFFFFFu; }

inline std::uint32_t call(std::uint32_t offset, std::uint32_t a0, std::uint32_t a1 = 0) {
    iop::Cpu c{};
    c.r[4] = a0; c.r[5] = a1; c.r[29] = kStack; c.r[31] = 0x1000;
    iop::call_hle(c, import(offset));
    return c.r[2];
}
inline std::uint32_t get_error() { return call(0x14, 0); }
inline std::uint32_t read_clock(std::uint32_t at) { return call(0x1C, at); }
inline std::uint32_t cd_sc(std::uint32_t code, std::uint32_t param = 0) { return call(0x24, code, param); }

inline std::uint32_t cd_rc(std::uint32_t at) { return call(0x2C, at); }

inline std::uint8_t byte(std::uint32_t at) { return *iop::ram_ptr(at); }
inline bool bcd_in(std::uint8_t v, unsigned lo, unsigned hi) {
    if ((v & 0xF) > 9 || (v >> 4) > 9) return false;
    const unsigned n = (v >> 4) * 10 + (v & 0xF);
    return n >= lo && n <= hi;
}

inline void check_clock(std::uint32_t (*read)(std::uint32_t), const char *message) {
    std::memset(iop::ram_ptr(kClock), 0xEE, 8);
    check(read(kClock) == 1, message);
    check(byte(kClock + 0) == 0, "the clock's status is 0 (read fine)");
    check(bcd_in(byte(kClock + 1), 0, 59) && bcd_in(byte(kClock + 2), 0, 59), "second and minute are BCD, 0 to 59");
    check(bcd_in(byte(kClock + 3), 0, 23), "hour is BCD, 0 to 23");
    check(byte(kClock + 4) == 0, "the pad byte is 0");
    check(bcd_in(byte(kClock + 5), 1, 31) && bcd_in(byte(kClock + 6), 1, 12), "day and month are BCD, 1 to 31 and 1 to 12");
    check(bcd_in(byte(kClock + 7), 0, 99), "year is BCD");
    check((byte(kClock + 6) & 0x80) == 0, "the month's top bit is clear");
}

inline void check_rc() {
    check_clock(cd_rc, "sceCdRC returns 1");
    check(cd_rc(0) == 0, "a null pointer is refused (answer 0)");

    // Retry when the clock ticks between calls.
    bool same = false;
    for (int attempt = 0; attempt < 3 && !same; ++attempt) {
        cd_rc(kClock);
        read_clock(kClock + 0x20);
        same = std::memcmp(ps2::iop::ram_ptr(kClock), ps2::iop::ram_ptr(kClock + 0x20), 8) == 0;
    }
    check(same, "sceCdRC and sceCdReadClock give the same bytes");
}

inline int run(Imports profile) {
    iop::reset();
    hw::reset();
    const int id = iop::load_module_buffer(module(profile), "driver.irx", "");
    check(id > 0, "synthetic IOP module loads");
    if (id <= 0) return 1;
    g_base = kernel::modules().at(id).base;
    iop::run(8192);
    const auto last = profile == Imports::clock_and_rc ? 0x2Cu : 0x24u;
    for (unsigned offset = 0x14; offset <= last; offset += 8)
        check(iop::ram32(g_base + offset) >> 26 == iop::kHleOpcode, "the imports link to HLE");
    check_clock(read_clock, "sceCdReadClock returns 1");
    if (profile == Imports::clock_and_rc) check_rc();

    // sceCdSC: the last error and the stream flag (codes -1, 0, 1, 2, -2)
    iop::set_ram32(kParam, 0x7777);
    check(cd_sc(0xFFFFFFFFu, kParam) == 0 && iop::ram32(kParam) == 0, "code -1: no stream, last error 0 at *param");
    check(cd_sc(1, kParam) == 1 && iop::ram32(kParam) == 0, "code 1 sets the stream flag and gives it");
    check(cd_sc(0xFFFFFFFFu, kParam) == 1, "code -1 reads it back");
    check(cd_sc(0, kParam) == 0 && cd_sc(0xFFFFFFFFu, kParam) == 0, "code 0 clears it");
    iop::set_ram32(kParam, 0x0E);
    check(cd_sc(0xFFFFFFFEu, kParam) == 0x0E && get_error() == 0x0E, "code -2 sets the last error, sceCdGetError sees it");
    cd_sc(0xFFFFFFFFu, kParam);
    check(iop::ram32(kParam) == 0x0E, "code -1 hands that error to *param");
    iop::set_ram32(kParam, 0);
    cd_sc(0xFFFFFFFEu, kParam);
    check(get_error() == 0, "and 0 sets it back");

    // Plain values: version, timeouts, a read in flight, modes
    check(cd_sc(0xFFFFFFF7u) == 0x0226, "code -9: cdvdman's version (2.38)");
    check(cd_sc(0xFFFFFFF1u) == 15000 && cd_sc(0xFFFFFFEFu) == 5000, "codes -15 and -17: the default timeouts, 15000 and 5000 ms");
    check(cd_sc(0xFFFFFFFDu) == 0, "code -3: no read is running");
    check(cd_sc(0xFFFFFFF4u) == 1 && cd_sc(0xFFFFFFF3u) == 1 && cd_sc(0xFFFFFFEAu) == 1, "codes -12, -13, -22 give 1");
    iop::set_ram32(kParam, 3);
    check(cd_sc(0xFFFFFFF8u, kParam) == 1, "code -8 (spin control) gives 1");
    iop::set_ram32(kParam, 6);
    check(cd_sc(0xFFFFFFF6u, kParam) == 6, "code -10 gives the EE call it was told");
    iop::set_ram32(kParam, 0);
    check(cd_sc(0xFFFFFFF6u, kParam) == 0, "and 0 when none runs");

    // A code that cdvdman does not know gives 0, and the pointer stays untouched
    iop::set_ram32(kParam, 0x1234);
    check(cd_sc(0xFFFFFF00u, kParam) == 0 && iop::ram32(kParam) == 0x1234, "an unknown code gives 0 and leaves *param");

    if (failed) { std::fprintf(stderr, "%d check(s) failed\n", failed); return 1; }
    std::puts(profile == Imports::clock_and_rc ? "cdvd sceCdSC and sceCdRC: ok" : "cdvd retail clock and status: ok");
    return 0;
}
} // namespace cdvd_clock
