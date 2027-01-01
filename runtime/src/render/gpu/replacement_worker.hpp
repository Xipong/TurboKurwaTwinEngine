#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

namespace ps2::renderer::gpu::replacement {
// Leave room for EE, VU and rendering. An unknown host gets the small-host policy.
constexpr unsigned reader_count(unsigned hardware_threads) noexcept {
    return hardware_threads>=16 ? 3 : hardware_threads>=12 ? 2 : 1;
}

// The worker receives resolved file identities only. The render owner alone
// touches immutable source evidence, the replacement cache, and frame batch data.
// Source identities remain valid until the consumer joins this worker.
// Intake::read reserves the actual payload cost before allocating the image.
// Concurrent calls must use independent local state, immutable source records
// and thread-safe reads from any shared bank. No renderer/cache calls here.
template<class Source, class Intake>
class Worker {
    struct Job {
        const Source *source;
        Intake intake{};
        bool ready = false;
        std::uint64_t rank{};
        std::size_t reserved{};
    };

public:
    // Independent immutable intake is the default. A stateful reader must pass 1.
    explicit Worker(std::size_t cache_budget, unsigned lanes=reader_count(std::thread::hardware_concurrency()))
        : cache_budget_(cache_budget) {
        lanes=std::clamp(lanes,1u,3u);
        try {
            for (unsigned i=0;i<lanes;++i) threads_[i]=std::thread([this] { run(); });
        } catch (...) {
            stop_and_join();
            throw;
        }
    }
    ~Worker() {
        stop_and_join();
    }

    bool enqueue(const Source &source) {
        {
            std::lock_guard lock(mutex_);
            if (jobs_.size() == job_limit) return false;
            jobs_.push_back(Job{&source, {}, false, next_rank_});
            ++next_rank_;
        }
        changed_.notify_all();
        return true;
    }

    // One publication interval. An oversized first image can progress alone;
    // failed jobs consume no bytes, even after the budget has been exhausted.
    // The render owner installs each result outside the worker lock. Return
    // whether another interval could make progress behind a charged image.
    template<class Publish>
    bool drain_ready(Publish publish) {
        std::size_t remaining = frame_budget;
        while (auto job = take(remaining))
            publish(*job->source, std::move(job->intake));
        return remaining != frame_budget;
    }

private:
    static constexpr std::size_t frame_budget = 4u << 20;

    std::optional<Job> take(std::size_t &remaining) {
        std::optional<Job> job;
        {
            std::lock_guard lock(mutex_);
            if (jobs_.empty() || !jobs_.front().ready) return {};
            const auto &intake = jobs_.front().intake;
            const auto payload = intake.image ? intake.bytes : 0;
            if (remaining != frame_budget && payload > remaining) return {};
            remaining -= std::min(remaining, payload);
            job = std::move(jobs_.front());
            jobs_.pop_front();
            --started_;
            staged_ -= job->reserved;
        }
        if (job->reserved) changed_.notify_all();
        return job;
    }

    static constexpr std::size_t job_limit = 16;
    static constexpr std::size_t staging_budget = 16u << 20;
    const std::size_t cache_budget_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Job> jobs_;
    std::size_t started_ = 0, staged_ = 0;
    // The rank frontier serializes reservations, not reads. A later source
    // must not take all staging credit while the front is still reading its
    // header. Each rank advances exactly once, including failed headers and
    // over-budget requests. Only equality is needed, even across wraparound.
    std::uint64_t next_rank_{}, admission_rank_{};
    bool stop_ = false;
    std::array<std::thread,3> threads_;

    void stop_and_join() noexcept {
        {
            std::lock_guard lock(mutex_);
            stop_=true;
        }
        changed_.notify_all();
        for (auto &t:threads_) if (t.joinable()) t.join();
    }

    bool wait_rank(std::unique_lock<std::mutex> &lock, std::uint64_t rank) {
        changed_.wait(lock,[&] { return stop_ || rank==admission_rank_; });
        return !stop_;
    }

    Job *claim() {
        std::unique_lock lock(mutex_);
        changed_.wait(lock,[this] {return stop_ || started_<jobs_.size();});
        return stop_ ? nullptr : &jobs_[started_++];
    }

    void run() {
#if defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
        setpriority(PRIO_PROCESS, 0, 5);
#endif
        // Deque end operations preserve active job addresses.
        while(auto *job=claim()) {
            // Intake's contract is one admission attempt (or none if header
            // validation fails), then independent immutable file/CPU work.
            bool decided=false;
            std::size_t reserved=0;
            auto intake=Intake::read(*job->source,[&](std::size_t bytes) {
                std::unique_lock lock(mutex_);
                if (decided || !wait_rank(lock,job->rank)) return false;
                if (bytes<=cache_budget_) {
                    changed_.wait(lock,[&] {
                        return stop_ || staged_==0 ||
                               (bytes<=staging_budget && staged_<=staging_budget-bytes);
                    });
                    if (stop_) return false;
                    staged_+=bytes;
                    reserved=bytes;
                }
                decided=true;
                ++admission_rank_;
                lock.unlock();
                changed_.notify_all();
                return bytes<=cache_budget_;
            });
            // Only a skipped admission or returned credit can unblock a peer.
            const bool wake = !decided || (!intake.image && reserved);
            {
                std::unique_lock lock(mutex_);
                // A failed header never called admit. It still owns a rank.
                if (!decided && wait_rank(lock,job->rank)) ++admission_rank_;
                if (!intake.image) staged_-=std::exchange(reserved,0);
                job->reserved=reserved;
                job->intake=std::move(intake);
                job->ready=true;
            }
            if (wake) changed_.notify_all();
        }
    }
};

} // namespace ps2::renderer::gpu::replacement
