#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <utility>

namespace ps2::renderer {

// Only adjacent releases in the same acquired FIFO prefix can
// share a traversal. The bounding interval is a rejection test, not a
// merged allocation: holes, overlapping frees and authored times matter.
template<class Stamp,unsigned Capacity> struct SceneRetirements {
    static_assert(Capacity>0);
    struct Range {
        std::uint32_t begin,bytes;
        Stamp retired;
        bool contains(std::uint32_t address) const noexcept {
            return address>=begin && address-begin<bytes;
        }
    };
    static constexpr unsigned capacity=Capacity;
    SceneRetirements()=default;
    SceneRetirements(std::uint32_t begin,std::uint32_t bytes,Stamp time={}) {
        append(begin,bytes,time);
    }
    bool append(std::uint32_t begin,std::uint32_t bytes,Stamp time) noexcept {
        if(count==items.size())return false;
        items[count++]={begin,bytes,time};
        first=std::min(first,begin);
        end=std::max(end,std::uint64_t(begin)+bytes);
        return true;
    }
    std::span<const Range> ranges() const noexcept {return {items.data(),count};}
    // Deliver the original ordered stamps once per matching release, even
    // when an instance and its resource share an address.
    void visit(std::uint32_t resource,std::uint32_t instance,const auto &apply) const {
        if(!covers(resource) && !covers(instance))return;
        for(const auto &range:ranges())
            if(range.contains(resource) || range.contains(instance))apply(range.retired);
    }
    bool covers(std::uint32_t address) const noexcept {
        return address>=first && std::uint64_t(address)<end;
    }
private:
    std::array<Range,capacity> items{};
    unsigned count{};
    std::uint32_t first{UINT32_MAX};
    std::uint64_t end{};
};

// Resource caches and idle pools only ask whether an address died, often
// thousands of times per batch. Build one union for those lookups; never
// use it to deliver authored times, which still come from the FIFO ranges.
template<class Batch> class SceneRetirementLookup {
public:
    explicit SceneRetirementLookup(const Batch &batch) noexcept : batch(batch) {
        const auto ranges=batch.ranges();
        if(ranges.size()<=4)return; // avoid sorting and indexing small releases
        indexed=true;
        for(const auto &range:ranges) {
            if(range.bytes)intervals[size++]={range.begin,std::uint64_t(range.begin)+range.bytes};
        }
        // Unreachable addresses beyond the guest's 32-bit address space
        // still need wide ends so a range at UINT32_MAX doesn't wrap.
        std::sort(intervals.begin(),intervals.begin()+size,
                  [](const Interval &a,const Interval &b){return a.begin<b.begin;});
        unsigned merged{};
        for(unsigned i=0;i<size;++i) {
            const auto part=intervals[i];
            if(merged && part.begin<=intervals[merged-1].end)
                intervals[merged-1].end=std::max(intervals[merged-1].end,part.end);
            else intervals[merged++]=part;
        }
        size=merged;
    }
    SceneRetirementLookup(Batch &&)=delete;
    const Batch &ordered() const noexcept {return batch;}
    bool contains(std::uint32_t address) const noexcept {
        if(!batch.covers(address))return false;
        if(!indexed) {
            for(const auto &range:batch.ranges())if(range.contains(address))return true;
            return false;
        }
        const auto first=intervals.begin();
        const auto after=std::upper_bound(first,first+size,address,
            [](std::uint32_t value,const Interval &part){return value<part.begin;});
        return after!=first && address<(after-1)->end;
    }

private:
    struct Interval { std::uint32_t begin; std::uint64_t end; };
    const Batch &batch;
    std::array<Interval,Batch::capacity> intervals;
    unsigned size{};
    bool indexed{};
};

// A bounded rejection proof over the low-word address pages admitted to an
// owner. Aliases, stale pages and large releases always use exact retirement.
// Callers decide when their entire owner domain can safely reset coverage.
class SceneRetirementPages {
    static constexpr unsigned page_shift=12;
    static constexpr unsigned page_slots=8192; // fold at 32 MiB
    std::array<std::uint64_t,page_slots/64> pages{};
public:
    void clear() noexcept {pages.fill(0);}
    void mark(std::uint32_t address) noexcept {
        const auto page=(address>>page_shift)%page_slots;
        pages[page/64]|=std::uint64_t(1)<<(page%64);
    }
    bool may_touch(const auto &lookup) const noexcept {
        for(const auto &range:lookup.ordered().ranges()) {
            if(!range.bytes)continue;
            const auto first=range.begin>>page_shift;
            const auto end=std::min(std::uint64_t(range.begin)+range.bytes,std::uint64_t{1}<<32);
            const auto last=std::uint32_t((end-1)>>page_shift);
            // Up to 64 pages occupy at most two words. Fold only the
            // indices so crossing the 32 MiB boundary checks both ends.
            if(last-first>=64)return true;
            const auto lo=UINT64_MAX<<(first%64);
            const auto hi=UINT64_MAX>>(63-last%64);
            const auto head=pages[first/64%pages.size()]&lo;
            if(first/64==last/64) {
                if(head&hi)return true;
            } else if(head || (pages[last/64%pages.size()]&hi))return true;
        }
        return false;
    }
};

// Stable nodes permit a checked successor hint across rehashes. Only an
// admission advances it. The adapter supplies the instance address, payload
// and the procedure for retiring stale resources inside surviving nodes.
template<class Key,class Payload,class Hash> struct ScenePublications {
    struct State : Payload {
        std::pair<const Key,State> *following{};
        std::uint64_t resource{};
    };
    using Table=std::unordered_map<Key,State,Hash>;
    Table entries;
    State *last{};
    SceneRetirementPages retirement_pages;
    ScenePublications()=default;
    ScenePublications(const ScenePublications &)=delete;
    ScenePublications &operator=(const ScenePublications &)=delete;

    typename Table::value_type *find(const Key &key) {
        if(last && last->following && last->following->first==key)return last->following;
        const auto prior=entries.find(key);
        return prior==entries.end() ? nullptr : &*prior;
    }
    State &admit(const Key &key,typename Table::value_type *entry) {
        if(!entry) {
            entry=&*entries.try_emplace(key).first;
            retirement_pages.mark(Payload::address(key));
            // Acquisition may fail before publishing the resource.
            retirement_pages.mark(0);
        }
        if(last)last->following=entry;
        last=&entry->second;
        return *last;
    }
    void publish_resource(State &state,std::uint64_t resource) noexcept {
        // Never unmark the previous page: idle and delayed returns can
        // still reference earlier publications.
        if(state.resource!=resource)retirement_pages.mark(std::uint32_t(resource));
        state.resource=resource;
    }
    void clear() {last=nullptr;entries.clear();retirement_pages.clear();}
    void retire(const auto &lookup) {
        last=nullptr;
        if(!retirement_pages.may_touch(lookup))return;
        std::erase_if(entries,[&](const auto &entry) {
            return lookup.contains(std::uint32_t(entry.second.resource)) ||
                   lookup.contains(Payload::address(entry.first));
        });
        for(auto &[key,state]:entries) {
            state.following=nullptr;
            state.retire(lookup);
        }
    }
};

} // namespace ps2::renderer
