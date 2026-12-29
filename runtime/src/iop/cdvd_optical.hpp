#pragma once

#include "iop/cdvd.hpp"
#include "iop/read_publication.hpp"

namespace ps2::iop::kernel::cdvd {

// Both ISO readers and installations split into volumes expose sectors.
// Only a mounted optical image has a virtual seek and transfer deadline.
struct Optical {
    static bool installed() { return disc::is_native_data(); }
    static auto find(const std::string &name, int layer) { return disc::find(name, layer); }
    static auto layer1_start() { return disc::layer1_start(); }
    static void reset() {}
    static void prefetch(std::uint32_t lsn, std::uint32_t count) { disc::ready(lsn, count); }
    static void prepare(const Job &job, ReadSource) { prefetch(job.a, job.b); }

    static bool publish(const Job &job) {
        if (!disc::ready(job.a, job.b)) return false;
        if (job.kind == kJobFsvRead) disc::read_sectors(job.a, job.b, ee_sink(job));
        else read_disc_to_iop(job.a, job.b, job.c);
        return true;
    }
};

} // namespace ps2::iop::kernel::cdvd
