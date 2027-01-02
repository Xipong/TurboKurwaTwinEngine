#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace ps2::renderer::gpu {

// A source backlog can retain many different tapes. This bounded index
// owns none of their geometry. Hashes only select candidates; the caller
// proves equality of all immutable inputs, including topology and endpoints.
template<class Geometry,unsigned Capacity,unsigned Buckets> class SceneGeometryHistory {
    static_assert(Capacity && Buckets && !(Buckets & (Buckets-1)));
    static constexpr unsigned capacity=Capacity,buckets=Buckets,absent=capacity,empty=capacity+1;
    struct Entry {
        std::weak_ptr<const Geometry> geometry;
        std::uint64_t key{};
        unsigned previous=empty,next=absent;
    };
    std::array<Entry,capacity> entries_;
    std::array<unsigned,buckets> heads_;
    std::weak_ptr<const Geometry> latest_;
    unsigned cursor_{},written_{},size_{};

    void erase(unsigned index) {
        auto &entry=entries_[index];
        if(entry.previous==empty)return; // zero is a valid hash
        if(entry.previous==absent)heads_[entry.key&(buckets-1)]=entry.next;
        else entries_[entry.previous].next=entry.next;
        if(entry.next!=absent)entries_[entry.next].previous=entry.previous;
        entry={};
        --size_;
    }
public:
    SceneGeometryHistory() {heads_.fill(absent);}
    void clear() {
        entries_={};heads_.fill(absent);latest_.reset();cursor_=written_=size_=0;
    }
    std::size_t size() const {return size_;}
    auto latest() const {return latest_.lock();}
    void touch(const std::shared_ptr<const Geometry> &geometry) {latest_=geometry;}
    // Try the exact parent first, even if it is outside the recent window.
    void visit_recent(const std::shared_ptr<const Geometry> &parent,unsigned limit,const auto &visit) const {
        if(parent && visit(*parent))return;
        for(unsigned offset=0;offset<std::min(written_,limit);++offset) {
            auto prior=entries_[(cursor_+capacity-1-offset)%capacity].geometry.lock();
            if(prior && prior!=parent && visit(*prior))break;
        }
    }
    std::shared_ptr<const Geometry> find(std::uint64_t key,const auto &matches) {
        for(auto index=heads_[key&(buckets-1)];index!=absent;) {
            const auto &entry=entries_[index];
            const auto next=entry.next;
            if(auto geometry=entry.geometry.lock()) {
                if(entry.key==key && matches(*geometry))return geometry;
            } else erase(index);
            index=next;
        }
        return {};
    }
    void remember(std::uint64_t key,const std::shared_ptr<const Geometry> &geometry) {
        erase(cursor_);
        auto &head=heads_[key&(buckets-1)];
        entries_[cursor_]={geometry,key,absent,head};
        if(head!=absent)entries_[head].previous=cursor_;
        head=cursor_;
        cursor_=(cursor_+1)%capacity;
        written_=std::min(written_+1,capacity);
        ++size_;
    }
};

// Render-owner weak index. Incremental sweeping occurs only on admission;
// eviction drops the lookup, never a reader's retained page or image.
template<class Key,class T,class Offset=std::uint32_t,std::size_t Limit=0,unsigned Sweep=8>
class WeakSceneIndex {
    struct Slot {std::weak_ptr<T> value;Offset offset;};
    std::map<Key,Slot> entries_;
    Key cursor_{};
    auto advance() {
        auto it=entries_.upper_bound(cursor_);
        if(it==entries_.end())it=entries_.begin();
        cursor_=it->first;
        return it;
    }
public:
    std::size_t size() const {return entries_.size();}
    void clear() {entries_.clear();cursor_={};}
    std::pair<std::shared_ptr<T>,Offset> find(const Key &key) {
        if(auto it=entries_.find(key);it!=entries_.end()) {
            if(auto value=it->second.value.lock())return {std::move(value),it->second.offset};
            entries_.erase(it);
        }
        return {};
    }
    void remember(const Key &key,const std::shared_ptr<T> &value,Offset offset={}) {
        for(unsigned i=0;i<Sweep && !entries_.empty();++i) {
            auto it=advance();
            if(it->second.value.expired())entries_.erase(it);
        }
        if constexpr(Limit)if(entries_.size()>=Limit)entries_.erase(advance());
        entries_.insert_or_assign(key,Slot{value,offset});
    }
};

// The last match is a fast path only. Publishing evicts in FIFO order;
// a failed binding creation need not displace any working slot.
template<class Binding,std::size_t Capacity> class SceneBindingRing {
    static_assert(Capacity>0);
    std::array<Binding,Capacity> entries_{};
    std::size_t next_{},last_{},written_{};
public:
    const Binding *find(const auto &matches) {
        if(written_ && matches(entries_[last_]))return &entries_[last_];
        for(std::size_t i=0;i<written_;++i)if(i!=last_ && matches(entries_[i])) {
            last_=i;
            return &entries_[i];
        }
        return nullptr;
    }
    const Binding *publish(Binding value) {
        entries_[next_]=std::move(value);
        last_=next_;
        next_=(next_+1)%Capacity;
        if(written_<Capacity)++written_;
        return &entries_[last_];
    }
    const auto &entries() const {return entries_;}
};

// Only the last reader can return a publication to this bounded idle stash.
// A resource change invalidates outstanding returns, not idle storage: each
// reused publication is compared with its actual previous inputs by the caller.
template<class T,std::size_t Capacity>
class PublicationPool : public std::enable_shared_from_this<PublicationPool<T,Capacity>> {
    static_assert(Capacity>0);
    std::mutex mutex;
    std::array<std::unique_ptr<T>,Capacity> idle;
    std::size_t count{};
    std::uint64_t resource{},generation{};

    void recycle(std::unique_ptr<T> instance,std::uint64_t lease_generation) noexcept {
        {
            const std::lock_guard lock(mutex);
            if(lease_generation==generation && count<idle.size())idle[count++]=std::move(instance);
        }
        // Resource owners can release other scene leases. Destruction must
        // happen outside the stash lock, including full/retired returns.
    }

public:
    std::pair<std::shared_ptr<T>,bool> acquire(std::uint64_t selected_resource) {
        std::unique_ptr<T> instance;
        std::uint64_t lease_generation;
        {
            const std::lock_guard lock(mutex);
            // Only the current resource can return a live publication. A
            // replacement starts a new return lifetime before any old range
            // can retire, without invalidating unrelated instance pools.
            if(resource!=selected_resource) {resource=selected_resource;++generation;}
            lease_generation=generation;
            if(count)instance=std::move(idle[--count]);
        }
        const bool reused=bool(instance);
        if(!instance)instance=std::make_unique<T>();
        auto release=[pool=this->weak_from_this(),lease_generation](T *value) noexcept {
            if(const auto owner=pool.lock())owner->recycle(std::unique_ptr<T>(value),lease_generation);
            else delete value;
        };
        return {std::shared_ptr<T>(instance.release(),std::move(release)),reused};
    }

    void retire(const auto &contains,const auto &resource_of) {
        std::array<std::unique_ptr<T>,Capacity> retired;
        std::size_t retired_count{};
        {
            const std::lock_guard lock(mutex);
            // Replaced resources already have obsolete return lifetimes.
            // Retirement of another instance must not turn this instance's
            // entire live backlog into cold allocations.
            if(contains(resource))++generation;
            for(std::size_t i=0;i<count;) {
                if(!contains(resource_of(*idle[i]))) {++i;continue;}
                retired[retired_count++]=std::move(idle[i]);
                if(i!=--count)idle[i]=std::move(idle[count]);
            }
        }
    }
};

// Local scratch storage, not publication leases. Borrowers clear references
// and apply any byte budget before returning an idle workspace.
template<class T,std::size_t Capacity> class IdleWorkspaces {
    std::array<std::unique_ptr<T>,Capacity> slots_;
public:
    std::unique_ptr<T> acquire() {
        for(auto &slot:slots_)if(slot)return std::move(slot);
        return std::make_unique<T>();
    }
    void release(std::unique_ptr<T> value) noexcept {
        for(auto &slot:slots_)if(!slot) {slot=std::move(value);return;}
    }
    void for_each(const auto &visit) {
        for(auto &slot:slots_)if(slot)visit(*slot);
    }
};

// CPU tapes are exclusively writable once all other scene leases are gone.
template<class T> std::shared_ptr<T> acquire_scene(std::vector<std::shared_ptr<T>> &scenes) {
    for(const auto &slot:scenes)if(slot.use_count()==1)return slot;
    return scenes.emplace_back(std::make_shared<T>());
}

// One recording owner, one ordered queue. A dropped CPU lease alone is not
// enough: encoded readers must also have been handed off before an overwrite.
// Re-reading identical, already valid contents never overwrites the storage.
template<class T> class OrderedSceneStorage {
    struct Slot {
        std::shared_ptr<T> value;
        unsigned width{},height{};
        bool submitted{};
        bool reusable() const {return submitted && value.use_count()==1;}
        std::uint64_t area() const {return std::uint64_t(width)*height;}
    };
    std::vector<Slot> slots_;
public:
    void handoff() {for(auto &slot:slots_)if(slot.value)slot.submitted=true;}
    void clear() {slots_.clear();}
    std::shared_ptr<T> find(const auto &matches) const {
        for(const auto &slot:slots_)if(slot.value && matches(*slot.value))return slot.value;
        return {};
    }
    // An incompatible extent must release its old backing before allocating.
    std::shared_ptr<T> acquire_exact(unsigned width,unsigned height,const auto &prepare) {
        Slot *available=nullptr;
        for(auto &slot:slots_) {
            if(!slot.value || slot.reusable()) {
                if(slot.value && slot.width==width && slot.height==height) {
                    prepare(*slot.value);
                    slot.submitted=false;
                    return slot.value;
                }
                if(!available)available=&slot;
            }
        }
        if(!available)available=&slots_.emplace_back();
        *available={};
        auto value=std::make_shared<T>();
        prepare(*value);
        *available={value,width,height};
        return value;
    }
    // Prefer the smallest fitting tile. On a miss replace the largest idle
    // allocation, preserving it if the factory throws.
    std::shared_ptr<T> acquire_best(unsigned width,unsigned height,const auto &make) {
        Slot *available=nullptr,*best=nullptr;
        for(auto &slot:slots_)if(slot.reusable()) {
            if(!available || slot.area()>available->area())available=&slot;
            if(width<=slot.width && height<=slot.height && (!best || slot.area()<best->area()))best=&slot;
        }
        if(best) {
            best->submitted=false;
            return best->value;
        }
        auto value=make();
        if(!available)available=&slots_.emplace_back();
        *available={value,value->width,value->height};
        return value;
    }
};

} // namespace ps2::renderer::gpu
