#pragma once

#include "../queue_wait.hpp"
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#if defined(__linux__)
#include <pthread.h>
#endif

namespace ps2::renderer::gpu {

// One recorder, one submitter. Every handoff already owns a GPU credit. The
// recorder may touch the borrowed submission ledger only at zero outstanding;
// returning a CPU slot says nothing about completion on the device timeline.
// All public operations (including shutdown) belong to the recorder. The
// ledger and wake targets must outlive the join, not just the last drain.
template<class Job, unsigned Capacity>
class SubmissionWorker {
    using Ticket = std::uint32_t;
    using Fence = std::uint64_t;
    using Execute = void (*)(Job &);
    using Wake = void (*)();
    // The high bit closes issued or marks a failed returned prefix. The ring
    // must divide the ticket period so a wrap never aliases a live slot.
    static constexpr Ticket flag = Ticket{1} << 31, mask = flag - 1;
    static_assert(std::has_single_bit(Capacity) && Capacity < flag);
    struct Slot {
        std::optional<Job> job;
        Wake wake{};
    };
    std::array<Slot, Capacity> slots_;
    std::atomic<Ticket> issued_{}, returned_{};
    std::atomic<Fence> previous_{};
    const Fence &last_;
    Execute execute_;
    std::exception_ptr failure_;
    std::thread thread_;

    void consume() noexcept {
#ifdef _WIN32
        using SetDescription = long (__stdcall *)(void *, const wchar_t *);
        if (auto kernel = GetModuleHandleW(L"kernel32.dll"))
            if (auto set = reinterpret_cast<SetDescription>(GetProcAddress(kernel, "SetThreadDescription")))
                set(GetCurrentThread(), L"ps2 submit");
#elif defined(__linux__)
        pthread_setname_np(pthread_self(), "ps2 submit");
#endif
        Ticket cursor = 0;
        for (;;) {
            const auto issued = issued_.load(std::memory_order_acquire);
            if (cursor == (issued & mask)) {
                if (issued & flag) return;
                queue_wait::wait(issued_, issued, -1);
                continue;
            }
            auto &slot = slots_[cursor % Capacity];
            const auto wake = slot.wake;
            if (!failure_) {
                try {
                    execute_(*slot.job);
                    previous_.store(last_, std::memory_order_release);
                } catch (...) {
                    // A partially submitted prefix cannot be retried. Release
                    // all queued leases in order without executing successors.
                    failure_ = std::current_exception();
                }
            }
            slot.job.reset();
            cursor = (cursor + 1) & mask;
            returned_.store(cursor | (failure_ ? flag : 0), std::memory_order_release);
            queue_wait::notify_one(returned_);
            // Never consult the slot after returning it: even the wake target
            // may already have been replaced by the recorder.
            if (wake) wake();
        }
    }

    Ticket next() const {
        const auto issued = issued_.load(std::memory_order_relaxed);
        if (issued & flag) throw std::logic_error("Submission worker closed");
        return issued;
    }
    unsigned pending(Ticket issued) const {
        const auto done = returned_.load(std::memory_order_acquire);
        if (done & flag) std::rethrow_exception(failure_);
        return (issued - done) & mask;
    }
    void join() noexcept {
        if (!thread_.joinable()) return;
        issued_.fetch_or(flag, std::memory_order_release);
        queue_wait::notify_one(issued_);
        thread_.join();
        for (auto &slot : slots_) slot.job.reset(); // abandoned, never published
    }

public:
    static constexpr unsigned capacity = Capacity;
    SubmissionWorker(Fence &last, Execute execute) : last_(last), execute_(execute) {
        if (!execute) throw std::invalid_argument("Missing submission callback");
        thread_ = std::thread([this] { consume(); });
    }
    ~SubmissionWorker() { join(); }
    SubmissionWorker(const SubmissionWorker &) = delete;
    SubmissionWorker &operator=(const SubmissionWorker &) = delete;

    unsigned outstanding() const { return pending(issued_.load(std::memory_order_relaxed)); }
    Fence published_fence() const {
        return outstanding() ? previous_.load(std::memory_order_acquire) : last_;
    }

    // Reservation cannot publish half-recorded work. A new reservation
    // replaces an abandoned one (e.g. recording failed before publication).
    Job &slot() {
        const auto issued = next();
        if (pending(issued) >= Capacity) throw std::logic_error("No admitted submission slot");
        return slots_[issued % Capacity].job.emplace();
    }
    // The wake callback is a nonthrowing notification only, not a ledger user.
    void publish(Job &job, Wake wake = nullptr) {
        const auto issued = next();
        const auto queued = pending(issued);
        auto &slot = slots_[issued % Capacity];
        if (queued >= Capacity || !slot.job || std::addressof(*slot.job) != std::addressof(job))
            throw std::logic_error("Invalid submission reservation");
        if (!queued) previous_.store(last_, std::memory_order_release);
        slot.wake = wake;
        issued_.store((issued + 1) & mask, std::memory_order_release);
        queue_wait::notify_one(issued_);
    }
    void drain() {
        const auto target = issued_.load(std::memory_order_relaxed) & mask;
        auto done = returned_.load(std::memory_order_acquire);
        while ((done & mask) != target) {
            queue_wait::wait(returned_, done, -1);
            done = returned_.load(std::memory_order_acquire);
        }
        if (done & flag) std::rethrow_exception(failure_);
    }
    void shutdown() {
        join();
        if (failure_) std::rethrow_exception(failure_);
    }
};

} // namespace ps2::renderer::gpu
