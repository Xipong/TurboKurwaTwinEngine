#pragma once
#include <cstddef>
#include <optional>

namespace ps2::renderer::gpu::replacement {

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
