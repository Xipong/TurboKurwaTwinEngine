#pragma once

#include "cdvd_stream_stat.hpp"
#include "ps2/disc.hpp"

namespace cdvd_stream {
// A fast host may have the bytes at issue. A cold read may take longer than
// the emulated transfer. In both cases the guest observes exactly one write.
inline void stream_deadlines() {
    namespace disc = ps2::disc;
    constexpr auto sector = disc::kSector;
    static bool ready = false;
    static unsigned reads = 0;
    const auto reader = [](std::uint64_t offset, void *out, std::size_t n) {
        std::memset(out, 0, n);
        if (offset == 16 * sector && n == sector) {
            std::memcpy(out, "\x01" "CD001\x01", 7);
            static_cast<std::uint8_t *>(out)[80] = 32;
        } else if (offset >= 24 * sector) {
            ++reads;
            std::memset(out, static_cast<int>(offset / sector), n);
        }
        return n;
    };
    check(disc::open("stream.iso", 32 * sector, reader, [](std::uint64_t, std::size_t) { return ready; }),
          "synthetic streaming disc opens");
    check(stream_call(24, 0, 0, 1) == 1, "start at sector 24");
    const auto advance = [](std::uint64_t ticks) { iop::run(ticks * iop::kClockDivider); };
    const auto transfer = iop::kernel::usec_to_cycles(400) + iop::kernel::usec_to_cycles(200);
    const auto retry = iop::kernel::usec_to_cycles(1000);
    constexpr std::uint32_t dst = 0x100000;
    for (unsigned i = 0; i != 2; ++i) {
        ps2::st32(dst, file_rpc::kSentinel);
        auto start = iop::cycles();
        check(stream_call(0, 1, dst, 2) == 1, "one sector admitted");
        const auto spent = iop::cycles() - start;
        if (spent >= transfer) { check(false, "RPC must return before transfer"); return; }
        advance(transfer - spent);
        check(ps2::ld32(dst) == file_rpc::kSentinel && reads == i, "no early publication");
        advance(1);
        if (!i) {
            check(ps2::ld32(dst) == file_rpc::kSentinel && !reads, "cold transfer retains its grant");
            ready = true;
            advance(retry - 1);
            check(ps2::ld32(dst) == file_rpc::kSentinel && !reads, "ready bytes wait for the next poll");
            advance(1);
        }
        check(ps2::ld32(dst) == 0x01010101u * (24 + i) && reads == i + 1,
              "each completion publishes the original sector once, in order");
        advance(retry + 1);
        check(reads == i + 1, "no orphaned retry after completion");
    }
}
} // namespace cdvd_stream
