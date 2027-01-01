#pragma once
#include "iop/kernel.hpp"
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace ps2::iop::kernel::cdvd {

// One host-only read lane. Neither the guest's scheduler/RAM nor any drive
// status is accessible to its worker. A canceled in-flight buffer still
// counts against the single credit until the worker finishes releasing it.
template<class Media>
class ReadAhead {
    using Bytes = std::unique_ptr<std::uint8_t[]>;
    struct Request {
        typename Media::Source source;
        std::uint32_t sector;
        std::size_t bytes;
        std::promise<Bytes> result;
    };
public:
    ~ReadAhead() {
        if (!worker_.joinable()) return;
        {
            std::lock_guard lock(mutex_);
            stop_=true;
        }
        wake_.notify_one();
        worker_.join();
    }

    void begin(const Job &job, typename Media::Source source = {}) {
        // Keep the original IOP limit even when an EE RPC asks for more.
        // A second scheduled reader never displaces or delays this credit.
        if (result_.valid() && !Media::current(mount_)) reset();
        if (result_.valid() || !job.b || job.b > kRamSize/Media::sector_bytes) return;
        try {
            const auto bytes=std::size_t(job.b)*Media::sector_bytes;
            // Only an EE movie job's d is an owned source token. A direct
            // stream waiter uses d as its ticket, not as a file selector.
            if (!source.read && (job.kind != kJobFsvRead || !job.d)) source=Media::prepare(job.a, job.b);
            if (!source.read) return;
            std::lock_guard lock(mutex_);
            if (busy_) return; // canceled prior work never delays admission
            if (!worker_.joinable()) worker_=std::thread([this] { run(); });
            Request request{std::move(source),job.a,bytes,{}};
            result_=request.result.get_future();
            mount_=request.source.mount;
            published_=std::move(request.source.published);
            job_=job;
            request_.emplace(std::move(request));
            busy_=true;
            wake_.notify_one();
        } catch (const std::exception &) { reset(); } // original scheduled read still owns delivery
    }

    bool matches(const Job &job) const {
        return result_.valid() && job_ == job;
    }
    bool ready(const Job &job) const {
        // A restored job or a second reader may have no staging credit.
        // They still observe the same poll sequence during replay.
        return matches(job) ? Media::ready(result_) : Media::ready(true);
    }
    Bytes take(const Job &job) {
        if (!matches(job)) return {};
        if (!Media::current(mount_)) {
            reset();
            return {};
        }
        const auto size=std::size_t(job.b)*Media::sector_bytes;
        auto published = std::move(published_);
        auto bytes = Media::await(job.a, size, result_);
        if (bytes && published) published();
        return bytes;
    }

    void cancel_stream() noexcept {
        if (result_.valid() && job_.kind == kJobCdStream) reset();
    }

    void reset() noexcept {
        // A promise future never joins the worker when its consumer is gone.
        result_={};
        published_={};
    }

private:
    void run() {
        std::unique_lock lock(mutex_);
        while (true) {
            wake_.wait(lock,[this] { return stop_ || request_; });
            if (stop_) return;
            auto request=std::move(*request_);
            request_.reset();
            lock.unlock();
            Bytes bytes;
            std::exception_ptr error;
            try {
                bytes=std::make_unique_for_overwrite<std::uint8_t[]>(request.bytes);
                Media::read(request.source, request.sector, request.bytes, bytes.get());
            } catch (...) { error=std::current_exception(); bytes.reset(); }
            request.source={};
            lock.lock();
            // The next owner acquiring mutex_ after result publication sees
            // the released staging slot, even if it immediately starts I/O.
            busy_=false;
            if (error) request.result.set_exception(std::move(error));
            else request.result.set_value(std::move(bytes));
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_;
    bool busy_{}, stop_{};
    std::optional<Request> request_;
    std::thread worker_;
    std::future<Bytes> result_;
    std::function<void()> published_;
    std::uint64_t mount_{};
    Job job_{};
};

} // namespace ps2::iop::kernel::cdvd
