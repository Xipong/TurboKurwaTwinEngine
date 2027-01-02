#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace ps2::audio {

// The playback owner supplies dense source keys and immutable decoded clips.
// A clip retains its encoded bytes and reports the full resident footprint.
// History includes misses, but only actual playback advances demand and LRU.
template<class Clip, std::size_t MaxEntries, std::uint32_t EpochLength = 512>
class ReplayCache {
    static_assert(MaxEntries && EpochLength);
    using Lease = std::shared_ptr<const Clip>;
    struct Resident {
        std::size_t key{};
        Lease clip;
    };
    using Nodes = std::list<Resident>;
    using Node = typename Nodes::iterator;
    struct History {
        Node node;
        std::uint32_t epoch{};
        std::uint8_t uses{};
        unsigned recent(std::uint32_t now) const {
            return unsigned(uses) >> std::min<std::uint32_t>(8, now - epoch);
        }
    };

public:
    // The worker never touches cache state. A lease can outlive eviction or
    // reset, but cannot yield a decoded clip on key or length alone.
    class Candidate {
    public:
        Lease match(std::span<const std::uint8_t> bytes) {
            if (!clip_ || !std::ranges::equal(bytes, clip_->encoded)) return {};
            return std::move(clip_);
        }
    private:
        friend class ReplayCache;
        Lease clip_;
    };

    explicit ReplayCache(std::size_t budget) : budget_(budget) {}
    ReplayCache(const ReplayCache &) = delete;
    ReplayCache &operator=(const ReplayCache &) = delete;

    // Allocate all metadata before enabling playback. No growth on the mixer.
    void reset(std::size_t keys = 0) {
        history_.clear();
        for (auto &entry : resident_) entry.clip.reset();
        spare_.splice(spare_.end(), resident_);
        bytes_ = publications_ = 0;
        if (keys) {
            spare_.resize(MaxEntries);
            history_.resize(keys, History{resident_.end()});
        }
    }

    Candidate candidate(std::size_t key) const {
        Candidate result;
        if (key < history_.size() && history_[key].node != resident_.end())
            result.clip_ = history_[key].node->clip;
        return result;
    }

    void remember(std::size_t key, const Lease &clip) {
        if (!clip || key >= history_.size()) return;
        auto &entry = history_[key];
        const auto epoch = publications_++ / EpochLength;
        const auto previous = entry.recent(epoch);
        entry.uses = static_cast<std::uint8_t>(std::min(255u, previous + 1));
        entry.epoch = epoch;
        if (entry.node != resident_.end()) {
            if (entry.node->clip == clip) {
                resident_.splice(resident_.begin(), resident_, entry.node);
                return;
            }
            discard(entry.node); // never leave stale bytes under this key
        }
        const auto cost = clip->footprint();
        if (clip->encoded.empty() || !cost || cost > budget_) return;

        // Under either node or byte pressure, require stronger prior demand
        // than every LRU victim. Plan the entire eviction before changing it.
        auto occupied = bytes_;
        auto oldest = resident_.end();
        while (occupied > budget_ - cost || (spare_.empty() && oldest == resident_.end())) {
            const auto &victim = *--oldest;
            if (history_[victim.key].recent(epoch) >= previous) return;
            occupied -= victim.clip->footprint();
        }
        while (bytes_ > occupied) discard(std::prev(resident_.end()));
        auto node = spare_.begin();
        *node = {key, clip};
        resident_.splice(resident_.begin(), spare_, node);
        entry.node = node;
        bytes_ += cost;
    }

private:
    void discard(Node node) {
        history_[node->key].node = resident_.end();
        bytes_ -= node->clip->footprint();
        node->clip.reset();
        spare_.splice(spare_.begin(), resident_, node);
    }

    const std::size_t budget_;
    Nodes resident_, spare_;
    std::vector<History> history_;
    std::size_t bytes_{};
    std::uint32_t publications_{};
};

} // namespace ps2::audio
