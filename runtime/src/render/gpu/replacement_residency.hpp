#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>
#include <optional>
#include <system_error>

namespace ps2::renderer::gpu::replacement {

enum class Submission { queued, full, waiting, refused };
enum class Failure { none, io, allocation, invalid };

// Render-owner state for one selected file. Publication, not wall time or
// repeated draws, advances retries. A retry is only issued on fresh demand.
class RequestState {
    std::uint64_t next_{};
    unsigned delay_{};
    bool pending_{}, refused_{};
public:
    bool waiting(std::uint64_t frame) const { return pending_ || frame<next_; }
    bool refused() const { return refused_; }
    void refuse() { refused_=true; }
    void defer(std::uint64_t frame) { next_=frame+1; }

    Submission enqueue(std::uint64_t frame, const auto &post) {
        if (refused_) return Submission::refused;
        if (waiting(frame)) return Submission::waiting;
        if (!post()) {
            defer(frame);
            return Submission::full;
        }
        pending_=true;
        return Submission::queued;
    }

    template<class Report>
    Failure complete(std::uint64_t frame, const std::exception_ptr &error, Report report) {
        pending_=false;
        next_=0;
        if (!error) return Failure::none;
        try {
            std::rethrow_exception(error);
        } catch (const std::bad_alloc &) {
            defer(frame);
            return Failure::allocation;
        } catch (const std::system_error &e) {
            // Sharing violations and pack updates must not poison valid keys.
            delay_=std::min(60u,delay_ ? 2*delay_ : 1u);
            next_=frame+delay_;
            report(Failure::io,e.what());
            return Failure::io;
        } catch (const std::exception &e) {
            refuse();
            report(Failure::invalid,e.what());
            return Failure::invalid;
        }
    }
};

// No victim list allocations in the render owner. Keep the byte target, not
// an entry count: an old lease may be released between proof and eviction.
struct EvictionPlan {
    std::size_t needed{};

    // After reserving the incoming entry, remove eligible LRU groups in the
    // same order as the probe. Each removal returns the actual bytes freed.
    template<class Retire>
    void commit(Retire retire_oldest) const {
        auto remaining=needed;
        while (remaining) {
            const auto freed=retire_oldest();
            if (freed>=remaining) break;
            remaining-=freed;
        }
    }
};

// The caller owns the recency order and visibility fence. Probe advances one
// group at a time: zero skips a pinned group, nullopt ends the eligible range.
// A failed admission must never evict even a single resident. No cache changes
// or new pins are allowed between a successful probe and commit.
template<class Probe>
[[nodiscard]] std::optional<EvictionPlan> plan_eviction(std::size_t budget,std::size_t resident,
        std::size_t incoming,Probe probe) {
    if (incoming>budget) return {};
    const auto allowed=budget-incoming;
    if (resident<=allowed) return EvictionPlan{};
    const auto needed=resident-allowed;
    auto remaining=needed;
    for (;;) {
        const auto available=probe();
        if (!available) return {};
        if (*available>=remaining) return EvictionPlan{needed};
        remaining-=*available;
    }
}

} // namespace ps2::renderer::gpu::replacement
