#pragma once
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>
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

// Stable cache nodes carry their own recency links. The owner must unlink a
// node before erasing it, and reset the list before replacing its storage.
// The same traversal serves both one-image entries and shared payload groups.
template<class Node>
class ResidentOrder {
    Node *oldest_{}, *newest_{};
public:
    ResidentOrder()=default;
    ResidentOrder(const ResidentOrder &)=delete;
    ResidentOrder &operator=(const ResidentOrder &)=delete;
    Node *oldest() const noexcept { return oldest_; }
    void reset() noexcept { oldest_=newest_=nullptr; }
    void unlink(Node &node) noexcept {
        if (node.older) node.older->newer=node.newer;
        else oldest_=node.newer;
        if (node.newer) node.newer->older=node.older;
        else newest_=node.older;
        node.older=node.newer=nullptr;
    }
    void touch(Node &node) noexcept {
        if (newest_==&node) return;
        if (node.newer) unlink(node);
        node.older=newest_;
        if (newest_) newest_->newer=&node;
        else oldest_=&node;
        newest_=&node;
    }
    // Per-adapter probe: nullopt ends the eligible range (a visibility or
    // pin barrier), zero skips an ineligible group, positive is byte cost.
    template<class Probe>
    auto plan(std::size_t budget, std::size_t resident, std::size_t incoming, Probe probe) const {
        auto *next=oldest_;
        return plan_eviction(budget,resident,incoming,[&]() -> std::optional<std::size_t> {
            if (!next) return {};
            const auto *node=next;
            next=node->newer;
            return probe(*node);
        });
    }
    // Follow the same policy at retirement. A pin that was released after
    // planning may become eligible. The caller must not acquire new pins or
    // mutate order in between. The callback retires the already unlinked node
    // and returns its actual freed bytes; it may destroy the node itself.
    template<class Probe,class Retire>
    void commit(const EvictionPlan &plan, Probe probe, Retire retire) {
        auto *next=oldest_;
        plan.commit([&] {
            while (next) {
                auto *node=next;
                next=node->newer;
                const auto cost=probe(*node);
                if (!cost) break;
                if (!*cost) continue;
                unlink(*node);
                return retire(*node);
            }
            throw std::logic_error("replacement residency changed during admission");
        });
    }
};

inline unsigned retry_delay(unsigned previous) noexcept {
    return previous>=30 ? 60 : previous ? previous*2 : 1;
}

// A group retains exact immutable words, but never a selected image: aliases
// may have different geometry, metadata and sampling policy. Memberships live
// in stable caller-owned map nodes. Reserve before eviction/publication so a
// failed allocation cannot discard existing art. Only the render owner touches
// this index. The digest is merely a shortlist; equality certifies sharing.
template<class Blocks,class Member>
class ImmutablePayloadGroups {
public:
    struct Group {
        Blocks blocks;
        std::vector<Member *> users;
        std::uint64_t digest{}, used{};
        Group *older{}, *newer{};
        bool startup_resident{};
        void reserve_user() {
            if (users.size()==users.capacity()) users.reserve(std::max<std::size_t>(1, users.size()*2));
        }
        void attach(Member &member) noexcept {
            assert(users.size()<users.capacity());
            member.user_index=users.size();
            users.push_back(&member);
        }
        void detach(Member &member) noexcept {
            const auto index=member.user_index;
            users[index]=users.back();
            users[index]->user_index=index;
            users.pop_back();
        }
        template<class Unpinned>
        bool evictable(Unpinned unpinned) const {
            return std::all_of(users.begin(),users.end(),[&](const Member *user) { return unpinned(*user); });
        }
    };
private:
    std::unordered_multimap<std::uint64_t,std::weak_ptr<Group>> groups_;
public:
    auto begin() const { return groups_.begin(); }
    auto end() const { return groups_.end(); }
    void clear() noexcept { groups_.clear(); }
    void swap(ImmutablePayloadGroups &other) noexcept { groups_.swap(other.groups_); }
    std::shared_ptr<Group> match(const Blocks &blocks, std::uint64_t digest) const {
        const auto [first,last]=groups_.equal_range(digest);
        for (auto it=first;it!=last;++it)
            if (auto group=it->second.lock(); group && group->blocks==blocks) return group;
        return {};
    }
    // When the cache is full, an incoming alias can match resident bytes
    // without allocating a second payload or guessing identity from a header.
    // Visit must deliver the exact contiguous source in bounded chunks.
    template<class Visit>
    Blocks match_stream(std::size_t bytes, Visit visit) const {
        std::vector<std::shared_ptr<Group>> candidates;
        for (const auto &[digest,weak]:groups_) {
            (void)digest;
            if (auto group=weak.lock(); group && std::as_bytes(std::span(group->blocks.data(),group->blocks.size())).size()==bytes)
                candidates.push_back(std::move(group));
        }
        std::size_t delivered=0;
        if (candidates.empty() || !visit([&](std::size_t offset,std::span<const char> chunk) {
            if (offset!=delivered || chunk.empty() || chunk.size()>bytes-delivered) return false;
            delivered+=chunk.size();
            std::erase_if(candidates,[&](const auto &candidate) {
                const auto data=std::as_bytes(std::span(candidate->blocks.data(),candidate->blocks.size()));
                return std::memcmp(chunk.data(),data.data()+offset,chunk.size())!=0;
            });
            return !candidates.empty();
        }) || delivered!=bytes || candidates.empty()) return {};
        return candidates.front()->blocks;
    }
    std::shared_ptr<Group> create(const Blocks &blocks,std::uint64_t digest) {
        auto group=std::make_shared<Group>();
        group->digest=digest;
        group->blocks=blocks;
        group->reserve_user();
        groups_.emplace(digest,group);
        return group;
    }
    void erase(const std::shared_ptr<Group> &group) {
        const auto [first,last]=groups_.equal_range(group->digest);
        const auto index=std::find_if(first,last,[&](const auto &node) {return node.second.lock()==group;});
        if (index==last) throw std::logic_error("replacement payload index lost resident group");
        groups_.erase(index);
    }
};

// Bounded memo values whose map nodes are stable: no list node allocation or
// extra key copy. The memo owns no source lease unless Value explicitly does.
template<class Key,class Value,class Hash,std::size_t Capacity>
class ResidentMemo {
    static_assert(Capacity>0);
    struct Node {
        Value value{};
        const Key *key{};
        Node *older{},*newer{};
    };
    std::unordered_map<Key,Node,Hash> entries_;
    ResidentOrder<Node> order_;
public:
    void clear() noexcept { order_.reset(); entries_.clear(); }
    Value *find(const Key &key) {
        const auto it=entries_.find(key);
        if (it==entries_.end()) return nullptr;
        order_.touch(it->second);
        return &it->second.value;
    }
    Value &get(const Key &key) {
        auto [it,inserted]=entries_.try_emplace(key);
        Node &node=it->second;
        if (inserted) node.key=&it->first;
        order_.touch(node);
        if (inserted && entries_.size()>Capacity) {
            auto *oldest=order_.oldest();
            const auto old=entries_.find(*oldest->key);
            order_.unlink(*oldest);
            entries_.erase(old);
        }
        return node.value;
    }
};

} // namespace ps2::renderer::gpu::replacement
