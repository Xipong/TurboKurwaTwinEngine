#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <ranges>
#include <utility>

namespace ps2::renderer::gpu {

// A later operation in the same recording can read a pending copy. Other
// recorders must wait for actual queue handoff, never merely an encoder end.
using SceneCaptureReceipt=std::shared_ptr<std::atomic_bool>;
inline bool capture_visible(const SceneCaptureReceipt &receipt,const SceneCaptureReceipt &recording={}) {
    return receipt && (receipt==recording || receipt->load(std::memory_order_acquire));
}

// Match both address and ownership to distinguish aliased subobjects and
// allocator address reuse without extending an operand's lifetime.
struct SceneOperand {
    std::weak_ptr<const void> owner;
    const void *address{};
    SceneOperand()=default;
    template<class T> SceneOperand(const std::shared_ptr<T> &value):owner(value),address(value.get()) {}
    bool expired() const {return address && owner.expired();}
    bool matches(const auto &value) const {
        return value.get()==address && !owner.owner_before(value) && !value.owner_before(owner);
    }
};

template<class Planes,class Target> struct ScenePrefixRecord {
    const Target *recorder{};
    std::shared_ptr<Planes> planes;
    std::uint64_t pixels{};
    bool speculative{};
};

// Entries describe a reusable prefix. The adapter defines exact equality,
// permanent expiration and retirement (a retired entry might be rebuilt
// from identical CPU inputs). Only a submitted recording publishes a result.
template<class Entry,class Target,std::size_t Capacity> class ScenePrefixCache {
    static_assert(Capacity>0);
    // Most recently sampled first. Observations and captures share slots.
    std::array<std::unique_ptr<Entry>,Capacity> entries;
    bool first_capture_available{true};
    auto spare_slot() {
        const auto empty=std::find(entries.begin(),entries.end(),nullptr);
        if(empty!=entries.end())return empty;
        const auto retired=std::find_if(entries.rbegin(),entries.rend(),[](const auto &entry){return entry->retired();});
        if(retired!=entries.rend())return std::prev(retired.base());
        const auto observed=std::find_if(entries.rbegin(),entries.rend(),[](const auto &entry){return !entry->planes;});
        return observed==entries.rend() ? entries.end() : std::prev(observed.base());
    }
public:
    std::unique_ptr<Entry> pending;
    const Target *restored_by{};
    Entry *find(const auto &scene) {
        for(auto &entry:entries)if(entry && entry->expired())entry.reset();
        const auto at=std::find_if(entries.begin(),entries.end(),[&](const auto &entry) {
            return entry && entry->matches(scene);
        });
        if(at==entries.end())return nullptr;
        std::rotate(entries.begin(),at,std::next(at));
        return entries.front().get();
    }
    bool can_capture_first(std::uint64_t pixels,std::uint64_t limit) {
        if(!first_capture_available || !pixels || pixels>limit/entries.size() || spare_slot()==entries.end())return false;
        // A first visit may reclaim retired descriptions' planes;
        // never evict a live capture to speculate about its replacement.
        for(const auto &entry:entries)if(entry) {
            if(entry->pixels>limit)return false;
            limit-=entry->pixels;
        }
        for(auto &entry:entries|std::views::reverse) {
            if(pixels<=limit)break;
            if(entry && entry->retired()) {limit+=entry->pixels;entry.reset();}
        }
        return pixels<=limit;
    }
    void reserve(std::uint64_t pixels,std::uint64_t limit) {
        // The caller has validated the requested size. Charge pending
        // storage before creating any of the new images.
        auto remaining=limit-pixels;
        for(auto &entry:entries)if(entry) {
            if(entry->pixels>remaining)entry.reset();
            else remaining-=entry->pixels;
        }
    }
    void submit(const auto &scene,const Target &target) {
        if(restored_by==&target) {
            restored_by=nullptr;
            if(auto *entry=find(scene); entry && entry->speculative) {
                entry->speculative=false;
                first_capture_available=true;
            }
        }
        if(!pending || pending->recorder!=&target)return;
        if(pending->planes) {
            // A repeated operand set proves that capture is useful.
            // A first-visit capture needs its own submitted restore
            // before another first visit may allocate. Older warm
            // entries cannot grant this permission repeatedly.
            first_capture_available=!pending->speculative;
            for(auto &entry:entries)if(entry)entry->speculative=false;
        }
        if(!find(scene)) {
            auto slot=spare_slot();
            if(slot==entries.end())slot=std::prev(entries.end());
            std::rotate(entries.begin(),slot,std::next(slot));
        }
        entries.front()=std::move(pending);
    }
};

// Two recorders on the same ordered queue may both paint the same prefix.
// Publication alone is not proof: an abandoned recording's receipt stays
// false. A reader retains its immutable key and planes through replacement.
template<class Description,class Storage> struct ScenePrefixExchange {
    using Key=std::shared_ptr<const Description>;
    using Planes=std::shared_ptr<const Storage>;
    using Receipt=SceneCaptureReceipt;
    struct Capture {
        Key key;
        Planes planes;
        Receipt submitted;
    };
    using CaptureLease=std::shared_ptr<const Capture>;
#if defined(__cpp_lib_atomic_shared_ptr) && __cpp_lib_atomic_shared_ptr >= 201711L
    std::atomic<CaptureLease> published;
#else
    // Older libc++ provides shared_ptr atomic operations only.
    CaptureLease published;
#endif
    CaptureLease publish(Key key,Planes planes,Receipt receipt) {
        auto captured=std::make_shared<const Capture>(Capture{std::move(key),std::move(planes),std::move(receipt)});
        std::atomic_store_explicit(&published,captured,std::memory_order_release);
        return captured;
    }
    void reset() noexcept {
        std::atomic_store_explicit(&published,CaptureLease{},std::memory_order_release);
    }
    std::pair<CaptureLease,CaptureLease> candidates(const ScenePrefixExchange &other,const auto &matches) const {
        const auto ready=[&](const ScenePrefixExchange &cache) -> CaptureLease {
            auto captured=std::atomic_load_explicit(&cache.published,std::memory_order_acquire);
            if(captured && capture_visible(captured->submitted) && matches(captured->key))return captured;
            return {};
        };
        auto cached=ready(*this),alternate=ready(other);
        if(!cached)cached=std::exchange(alternate,{});
        if(alternate && alternate->key==cached->key)alternate.reset();
        return {std::move(cached),std::move(alternate)};
    }
};

} // namespace ps2::renderer::gpu
