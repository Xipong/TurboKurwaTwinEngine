#pragma once

#include "iop/cdvd.hpp"
#include "disc/optical_read_ahead.hpp"
#include "iop/read_publication.hpp"

namespace ps2::iop::kernel::cdvd {

// Both storage layouts implement an optical address space. The backing
// file boundaries are not visible at the emulated drive.
struct Optical {
    static constexpr bool sector_image = true;
    static auto find(const std::string &name, int layer) { return disc::find(name, layer); }
    static auto layer1_start() { return disc::layer1_start(); }
    inline static ReadAhead<OpticalHost> ahead;
    static void reset() { ahead.reset(); }
    static void cancel_stream() { ahead.cancel_stream(); }
    static void prefetch(std::uint32_t lsn, std::uint32_t count) { disc::ready(lsn, count); }
    static void prepare(const Job &job, ReadSource) {
        // The direct blocking stream already sampled readiness in StRead
        // (or did not yet reach its deadline); do not introduce a new probe.
        if (job.kind != kJobCdStream) prefetch(job.a, job.b);
        ahead.begin(job);
    }

    static bool publish(const Job &job) {
        if (!disc::read_ready(disc::ready(job.a, job.b))) return false;
        // Ready decisions are identical to the synchronous optical path.
        // On recorded/normal readiness the owner joins any staged bytes.
        // A missing credit or a read restored from a checkpoint uses the
        // unchanged synchronous fallback.
        std::unique_ptr<std::uint8_t[]> staged;
        try { staged = ahead.take(job); }
        catch (const std::exception &) { /* original reader is the fallback */ }
        if (staged) {
            const auto bytes = std::size_t(job.b) * disc::kSector;
            if (job.kind == kJobFsvRead) ee_sink(job)(0, staged.get(), bytes);
            else publish_read(job.c, staged.get(), bytes);
        } else if (job.kind == kJobFsvRead) disc::read_sectors(job.a, job.b, ee_sink(job));
        else read_disc_to_iop(job.a, job.b, job.c);
        return true;
    }
};

} // namespace ps2::iop::kernel::cdvd
