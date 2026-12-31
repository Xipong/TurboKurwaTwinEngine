#pragma once
#include <algorithm>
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
// The worker receives resolved file identities only. The render owner alone
// touches immutable source evidence, the replacement cache, and frame batch data.
// Source identities remain valid until the consumer joins this worker.
// Intake::read reserves the actual payload cost before allocating the image.
template<class Source, class Intake>
class Worker {
    struct Job {
        const Source *source;
        Intake intake{};
        bool ready = false;
    };

public:
    explicit Worker(std::size_t cache_budget)
        : cache_budget_(cache_budget), thread_([this] { run(); }) {}
    ~Worker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        changed_.notify_one();
        thread_.join();
    }

    bool enqueue(const Source &source) {
        {
            std::lock_guard lock(mutex_);
            if (jobs_.size() == job_limit) return false;
            jobs_.push_back(Job{&source});
        }
        changed_.notify_one();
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
            staged_ -= payload;
        }
        changed_.notify_one();
        return job;
    }

    static constexpr std::size_t job_limit = 16;
    static constexpr std::size_t staging_budget = 16u << 20;
    const std::size_t cache_budget_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Job> jobs_;
    std::size_t started_ = 0, staged_ = 0;
    bool stop_ = false;
    std::thread thread_;

    void run() {
#if defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
        setpriority(PRIO_PROCESS, 0, 5);
#endif
        for (;;) {
            Job *job;
            {
                std::unique_lock lock(mutex_);
                changed_.wait(lock, [this] { return stop_ || started_ < jobs_.size(); });
                if (stop_) return;
                job = &jobs_[started_++]; // deque end operations preserve active job addresses
            }
            std::size_t reserved = 0;
            auto intake = Intake::read(*job->source, [&](std::size_t bytes) {
                if (bytes > cache_budget_) return false;
                std::unique_lock lock(mutex_);
                changed_.wait(lock, [&] {
                    return stop_ || staged_ == 0 ||
                           (bytes <= staging_budget && staged_ <= staging_budget - bytes);
                });
                if (stop_) return false;
                staged_ += bytes;
                reserved = bytes;
                return true;
            });
            std::lock_guard lock(mutex_);
            if (!intake.image) staged_ -= reserved;
            job->intake = std::move(intake);
            job->ready = true;
        }
    }
};

} // namespace ps2::renderer::gpu::replacement
