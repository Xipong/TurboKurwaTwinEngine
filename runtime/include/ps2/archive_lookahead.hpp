#pragma once
#include <algorithm>
#include <array>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <cstddef>
#include <cstdint>

namespace ps2::archive_lookahead {

// A small, process-local plan learned only from actual resolved requests.
// Two different preceding roots disambiguate commonly shared packs.
// Neither a predicted read nor a cache hit on that read trains this table.
struct Root {
    std::uint32_t ordinal{},bytes{};
    explicit operator bool() const noexcept {return bytes!=0;}
    bool operator==(const Root &) const =default;
};

template<std::size_t Capacity, unsigned Confirmations, std::size_t Depth>
class History {
    static_assert(Capacity && !(Capacity & (Capacity - 1)) && Confirmations && Depth);
    struct Edge {
        Root first,second,next;
        unsigned confidence{};
    };
    std::array<Edge,Capacity> edges_{};
    std::uint64_t mount_{};
    Root older_,last_;
    static std::size_t slot(Root a,Root b) noexcept {
        return (std::uint64_t(a.ordinal)*0x9e3779b1u ^
                std::uint64_t(b.ordinal)*0x85ebca77u) & (Capacity-1);
    }
    Root predict(Root a,Root b) const noexcept {
        if(!a || !b)return {};
        const auto &edge=edges_[slot(a,b)];
        return edge.first==a && edge.second==b && edge.confidence>=Confirmations ? edge.next : Root{};
    }
public:
    void interrupt() noexcept {older_={};last_={};}
    std::array<Root,Depth> observe(std::uint64_t mount,Root current) noexcept {
        if(mount_!=mount) {
            edges_={};interrupt();mount_=mount;
        }
        if(!mount || !current) {interrupt();return {};}
        // Consecutive consumers of one packed root are not scene transitions.
        if(current!=last_) {
            if(older_ && last_) {
                auto &edge=edges_[slot(older_,last_)];
                if(edge.first!=older_ || edge.second!=last_ || edge.next!=current)
                    edge={older_,last_,current,1};
                else if(edge.confidence<Confirmations)++edge.confidence;
            }
            older_=last_;last_=current;
        }
        std::array<Root, Depth> plan{};
        Root a = older_, b = last_;
        for (auto &step : plan) {
            const auto next = predict(a, b);
            if (!next || next == current || next == older_ ||
                std::find(plan.begin(), plan.end(), next) != plan.end()) break;
            step = next;
            a = b;
            b = next;
        }
        return plan;
    }
};

// Each lane owns its own thread. A replacement supersedes queued work only;
// the running job retains its original mount and never writes guest memory.
template<class Job, std::size_t Slots, void (*Execute)(Job &)>
class Worker {
    static_assert(Slots > 0);
public:
    using Plan = std::array<Job, Slots>;

    ~Worker() {
        if (!thread_.joinable()) return;
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();
        thread_.join();
    }

    void submit(Plan plan, bool only_if_empty = false) {
        const bool available = first_job(plan) != plan.end();
        {
            const std::lock_guard lock(mutex_);
            if (only_if_empty && first_job(next_) != next_.end()) return;
            if (available && !thread_.joinable()) thread_ = std::thread([this] { run(); });
            next_.swap(plan);
        }
        // A displaced job may release a whole mount. Retire it outside the lock.
        if (available) ready_.notify_one();
    }

    // A lower-priority hint never displaces a plan from an actual demand.
    void offer(Job hint) {
        if (hint) submit({std::move(hint)}, true);
    }

    void cancel_queued() { submit({}); }

private:
    static auto first_job(Plan &plan) {
        return std::find_if(plan.begin(), plan.end(), [](const Job &job) { return bool(job); });
    }

    void run() {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mutex_);
                auto slot = next_.end();
                ready_.wait(lock, [&] {
                    slot = first_job(next_);
                    return stopping_ || slot != next_.end();
                });
                if (stopping_) return;
                job.swap(*slot);
            }
            Execute(job);
        }
    }

    std::mutex mutex_;
    std::condition_variable ready_;
    Plan next_{};
    std::thread thread_;
    bool stopping_{};
};

} // namespace ps2::archive_lookahead