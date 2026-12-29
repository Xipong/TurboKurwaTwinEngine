#pragma once

// sceCdStStat (command 6 on server 0x80000595) returns the number of
// buffered sectors. Replying with lbn instead used to leave callers waiting.
#include "file_rpc.hpp"
#include "iop/kernel.hpp"
#include "ps2/state.hpp"

#include <cstdio>

namespace cdvd_stream {
namespace iop = ps2::iop;

inline int failed = 0;
inline void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::printf("FAIL: %s\n", message); }
}

// sceCdStream uses lbn, sector count, destination, command and read mode.
inline std::uint32_t stream_call(std::uint32_t lbn, std::uint32_t sectors, std::uint32_t buffer, std::uint32_t command) {
    const std::uint32_t args[5] = {lbn, sectors, buffer, command, 0};
    return file_rpc::call_word(0x80000595u, 9, args, sizeof args, 4096);
}

inline void refused_read(std::uint32_t count) {
    constexpr std::uint32_t dst = 0x110000;
    ps2::st32(dst, file_rpc::kSentinel);
    ps2::state::Writer before, after;
    iop::kernel::cdvdfsv_state(before);
    check(stream_call(0, count, dst, 2) == 0, "inactive or empty stream read returns no sectors");
    iop::kernel::cdvdfsv_state(after);
    check(before.out == after.out && ps2::ld32(dst) == file_rpc::kSentinel,
          "refused read preserves position, configuration and destination");
}

inline void status() {
    iop::reset();
    check(stream_call(0, 0, 0, 6) == 0, "no stream yet: the buffer holds nothing");
    check(stream_call(80, 8, 0x100000, 5) == 1, "sceCdStInit (80 sectors in 8 banks) answers 1");
    check(stream_call(0, 0, 0, 6) == 0, "set up but not started: nothing in the buffer");
    refused_read(1);
    check(stream_call(1000, 0, 0, 1) == 1, "sceCdStStart answers 1");
    check(stream_call(0, 0, 0, 6) == 70, "started: the buffer is full, 7 of its 8 banks of 10 sectors (this answered 0 before)");
    ps2::state::Writer snapshot;
    iop::kernel::cdvdfsv_state(snapshot);
    check(stream_call(0, 0, 0, 3) == 1, "sceCdStStop answers 1");
    check(stream_call(0, 0, 0, 6) == 0, "stopped: nothing in the buffer");
    refused_read(1);
    check(stream_call(64, 2, 0x100000, 5) == 1, "sceCdStInit again: 64 sectors in 2 banks");
    check(stream_call(500, 0, 0, 1) == 1, "sceCdStStart answers 1");
    check(stream_call(0, 0, 0, 6) == 32, "two banks: one bank of 32 sectors full");
    ps2::state::Reader restore(snapshot.out.data(), snapshot.out.size());
    iop::kernel::cdvdfsv_state(restore);
    restore.require_end();
    check(stream_call(0, 0, 0, 6) == 70, "restored stream reports the original capacity and bank count");
    refused_read(0);
    check(stream_call(64, 2, 0x100000, 5) == 1 && stream_call(0, 0, 0, 6) == 32,
          "EE reconfiguration changes capacity without stopping the stream");
}

inline int result() {
    std::printf("cdvd stream stat: %d failed\n", failed);
    return failed ? 1 : 0;
}
} // namespace cdvd_stream
