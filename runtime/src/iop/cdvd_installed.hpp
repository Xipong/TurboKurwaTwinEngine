#pragma once

#include "iop/cdvd.hpp"
#include "iop/cdvd_read_ahead.hpp"
#include "iop/read_publication.hpp"

namespace ps2::iop::kernel::cdvd {

// All scheduled consumers share one speculative host read. An owned movie
// keeps its source token in the guest job even if the credit is unavailable.
template<class Adapter>
struct Installed {
    inline static ReadAhead<Adapter> ahead;

    static constexpr bool sector_image = false;
    static auto find(const std::string &name, int) { return disc::find(name); }
    static constexpr std::uint32_t layer1_start() { return 0; }
    static void prefetch(std::uint32_t, std::uint32_t) {}
    static void reset() { ahead.reset(); }
    static void cancel_stream() { ahead.cancel_stream(); }

    static void prepare(Job &job, ReadSource source) {
        if (job.kind == kJobFsvRead && source == ReadSource::disc)
            job.d = Adapter::claim(job.a, job.b, job.c);
        if (job.kind != kJobFsvRead || !job.d) return ahead.begin(job);
        if (const auto *owner = Adapter::owner(job.d, job.a, job.b, job.c))
            ahead.begin(job, Adapter::source(*owner, job.a, job.b));
    }

    static bool publish_owned(const Job &job, std::size_t bytes, auto sink) {
        constexpr std::uint32_t read_error = 0x30; // SCECdErREAD
        const auto *owner = Adapter::owner(job.d, job.a, job.b, job.c);
        if (!owner) {
            if (ahead.matches(job)) ahead.reset();
            if (!Adapter::canceled(job.d)) set_disc_error(read_error);
        } else if (bytes) {
            if (!ahead.ready(job)) return false;
            std::unique_ptr<std::uint8_t[]> data;
            try {
                data = ahead.take(job);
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
        const auto bytes = static_cast<std::size_t>(job.b) * disc::kSector;
        if (job.kind != kJobFsvRead) {
            if (auto data = ahead.take(job)) publish_read(job.c, data.get(), bytes);
            else read_disc_to_iop(job.a, job.b, job.c);
            return true;
        }
        const auto sink = ee_sink(job);
        if (job.d) return publish_owned(job, bytes, sink);
        if (auto data = ahead.take(job)) sink(0, data.get(), bytes);
        else if (bytes) disc::read_sectors(job.a, job.b, sink);
        return true;
    }
};

} // namespace ps2::iop::kernel::cdvd
