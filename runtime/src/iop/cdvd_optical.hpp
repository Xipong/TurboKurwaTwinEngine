#pragma once

#include "iop/cdvd.hpp"
#include "iop/read_publication.hpp"

namespace ps2::iop::kernel::cdvd {

// Both storage layouts implement an optical address space. The backing
// file boundaries are not visible at the emulated drive.
struct Optical {
    static constexpr bool sector_image = true;
    static auto find(const std::string &name, int layer) { return disc::find(name, layer); }
    static auto layer1_start() { return disc::layer1_start(); }
    static void reset() {}
    static void prefetch(std::uint32_t lsn, std::uint32_t count) { disc::ready(lsn, count); }
    static void prepare(const Job &job, ReadSource) { prefetch(job.a, job.b); }

    static bool publish(const Job &job) {
        if (!disc::read_ready(disc::ready(job.a, job.b))) return false;
        if (job.kind == kJobFsvRead) disc::read_sectors(job.a, job.b, ee_sink(job));
        else read_disc_to_iop(job.a, job.b, job.c);
        return true;
    }
};

} // namespace ps2::iop::kernel::cdvd
