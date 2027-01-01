#pragma once

#include "ps2/optical_disc.hpp"
#include "disc/transfer.hpp"
#include "iop/cdvd_read_ahead.hpp"

namespace ps2::iop::kernel::cdvd {

// The same bounded staging lane used by installed-file media. Optical
// deadlines and replay probes stay with the CDVD owner; taking this future
// joins a cold read at the original deadline instead of adding a guest tick.
struct OpticalHost {
    using Source = disc::NativeRead;
    static constexpr auto sector_bytes = disc::kSector;
    static auto prepare(std::uint32_t lsn, std::uint32_t count) {
        return disc::prepare_sector_read(lsn, count);
    }
    static bool current(std::uint64_t mount) { return disc::native_read_current(mount); }
    static void read(const Source &source, std::uint32_t, std::size_t, void *out) {
        source.read(out);
    }
    static auto await(std::uint32_t lsn, std::size_t bytes, auto &result) {
        // Charge only the emulation owner's wait, not the worker's elapsed
        // time, and record exactly one published transfer.
        const disc::detail::TransferTimer timer("disc staged wait",
                                                  std::uint64_t{lsn} * disc::kSector, bytes);
        return result.get();
    }
};

} // namespace ps2::iop::kernel::cdvd
