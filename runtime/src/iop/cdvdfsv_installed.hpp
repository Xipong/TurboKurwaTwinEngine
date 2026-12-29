#pragma once
#include "iop/cdvdfsv.hpp"

namespace ps2::iop::kernel::cdvdfsv {

// An installed read can have an external owner, recorded in job.d. Only
// direct EE reads can claim one. Other reads use the mounted disc.
template<class Adapter>
struct InstalledMedia {
    static auto find(const std::string &name, int) { return disc::find(name); }
    static std::uint32_t layer1_start() { return 0; }
    static bool seek() { return true; }
    static std::uint64_t retry_cycles() { return kSlice; }

    static void issue(Job job, ReadSource source) {
        if (job.kind == kJobFsvRead && source == ReadSource::disc)
            job.d = Adapter::claim(job.a, job.b, job.c);
        // First check at the next unmasked IOP dispatch.
        schedule(now(), job);
        if (!job.d) return stage_disc_read(job);
        if (const auto *owner = Adapter::owner(job.d, job.a, job.b, job.c))
            stage_disc_read(job, Adapter::source(*owner, job.a, job.b));
    }

    static bool publish_owned(const Job &job, std::size_t bytes, auto sink) {
        constexpr std::uint32_t read_error = 0x30; // SCECdErREAD
        const auto *owner = Adapter::owner(job.d, job.a, job.b, job.c);
        if (!owner) {
            discard_disc_read(job);
            if (!Adapter::canceled(job.d)) set_disc_error(read_error);
        } else if (bytes) {
            if (!movie_read_ready(job)) return false;
            std::unique_ptr<std::uint8_t[]> data;
            try {
                data = await_disc_read(job);
                if (!data) {
                    data = std::make_unique_for_overwrite<std::uint8_t[]>(bytes);
                    Adapter::source(*owner, job.a, job.b).read(data.get());
                }
            } catch (const std::exception &) {
                data.reset();
                set_disc_error(read_error);
            }
            if (data) sink(0, data.get(), bytes);
        }
        Adapter::finish(job.d);
        return true;
    }

    static bool publish(const Job &job) {
        if (job.kind == kJobFsvIopRead) {
            complete_iop_disc_read(job);
            return true;
        }
        const auto bytes = static_cast<std::size_t>(job.b) * disc::kSector;
        const auto sink = ee_sink(job);
        if (job.d) return publish_owned(job, bytes, sink);
        if (auto data = await_disc_read(job)) sink(0, data.get(), bytes);
        else if (bytes) disc::read_sectors(job.a, job.b, sink);
        return true;
    }
};

} // namespace ps2::iop::kernel::cdvdfsv
