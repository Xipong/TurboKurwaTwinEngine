#pragma once
#include "iop/cdvdfsv.hpp"
#include "iop/read_publication.hpp"

namespace ps2::iop::kernel::cdvdfsv {

// The optical drive prefetches on issue and retries at the virtual deadline
// until the medium can deliver. Seeking also completes asynchronously.
struct OpticalMedia {
    static auto find(const std::string &name, int layer) { return disc::find(name, layer); }
    static std::uint32_t layer1_start() { return disc::layer1_start(); }
    static std::uint64_t delay(std::uint32_t sectors) {
        return usec_to_cycles(400) + static_cast<std::uint64_t>(sectors) * usec_to_cycles(200);
    }
    static bool seek() {
        schedule(now() + delay(0), Job{kJobFsvComplete});
        return false;
    }
    static std::uint64_t retry_cycles() { return usec_to_cycles(1000); }

    static void issue(const Job &job, ReadSource) {
        disc::ready(job.a, job.b);
        schedule(now() + delay(job.b), job);
    }

    static bool publish(const Job &job) {
        if (!disc::ready(job.a, job.b)) return false;
        if (job.kind == kJobFsvIopRead) read_disc_to_iop(job.a, job.b, job.c);
        else disc::read_sectors(job.a, job.b, ee_sink(job));
        return true;
    }
};

inline void install_optical() {
    Rpc<OpticalMedia>::install();
    register_job(kJobFsvComplete, [](const Job &) { sif::complete_call(0x80000595u); });
}

} // namespace ps2::iop::kernel::cdvdfsv
