#pragma once
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <exception>
#include <new>
#include <optional>
#include <system_error>
#include <type_traits>
#include <utility>

namespace ps2::renderer::gpu::replacement {

inline unsigned retry_delay(unsigned previous) noexcept {
    return previous>=30 ? 60 : previous ? previous*2 : 1;
}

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
            delay_=retry_delay(delay_);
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
        std::size_t bytes{};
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


// Render-owner storage. Directory records, not filenames or copies of a
// source, are keys. Clear (joins the worker) before changing the directory.
template<class Source,class Intake> class Worker;

enum class Pinned { skip, barrier };
enum class Arrivals { completed_frame, next_frame };
enum class PressureRetry { when_reclaimable, next_publication };
struct ResidencyPolicy {
    Pinned pinned;
    Arrivals arrivals;
    PressureRetry pressure;
};

struct BudgetStats {
    std::uint64_t load{}, evict{}, reject{}, cache_pressure{}, over_budget{}, streamed{}, queue_full{};
    std::uint64_t io_errors{}, bad_dds{}, dds_read_bytes{}; // includes partial reads
    std::size_t cachebytes{}; // resident bytes, not the sum over logical keys
};

enum class LoadEvent { loaded, over_budget, io, invalid };

// A decoded image is its own LRU node. Immutable packed words instead own
// one node per exact byte group, shared across independent image headers.
template<class Entry,class Blocks>
struct PayloadStorage {
    using Index=ImmutablePayloadGroups<Blocks,Entry>;
    using Node=typename Index::Group;
    struct Membership {
        std::shared_ptr<Node> payload;
        std::size_t user_index{};
    };
    Index index;
};
template<class Entry>
struct PayloadStorage<Entry,void> {
    using Node=Entry;
    struct Membership {
        Entry *older{}, *newer{};
        std::uint64_t used{};
        std::size_t bytes{};
    };
};

template<class Source,class Image,class Intake,class Blocks=void,class Stats=BudgetStats>
class ResidentBudget {
    static constexpr bool grouped=!std::is_void_v<Blocks>;
    struct Entry;
    using Storage=PayloadStorage<Entry,Blocks>;
    using Node=typename Storage::Node;
    struct Entry : Storage::Membership {
        const Source *source;
        std::shared_ptr<const Image> image;
        RequestState request;
        std::size_t waiting_bytes{};
        std::uint64_t waiting_revision{};
        explicit Entry(const Source &selected) : source(&selected) {}
        Entry(const Entry &)=delete;
        Entry &operator=(const Entry &)=delete;
        ~Entry() {
            if constexpr (grouped) if (this->payload) this->payload->detach(*this);
        }
    };
public:
    struct Notice {
        LoadEvent event;
        const char *message{};
        const Image *image{};
        std::size_t bytes{}, budget{};
    };
    using Report=void (*)(const Source &,Notice,const BudgetStats &) noexcept;
    Stats stats{};
    ResidentBudget(std::size_t budget, ResidencyPolicy policy, Report report=nullptr)
        : budget_(budget), policy_(policy), report_(report) {}
    std::size_t budget() const noexcept { return budget_; }
    bool empty() const noexcept { return entries_.empty(); }
    void start_reader() {
        if (!worker_) worker_=std::make_unique<Worker<Source,Intake>>(budget_);
    }
    void clear() {
        worker_.reset();
        order_.reset();
        entries_.clear();
        if constexpr (grouped) storage_.index.clear();
        stats={};
        extra_=revision_=publication_=clock_=frame_=previous_=0;
        requested_=false;
    }

    // Optional background work permits an original image while pending. A
    // permanently refused selection, or any unavailable synchronous one,
    // remains distinct from pending so callers need not fall through layers.
    std::shared_ptr<const Image> lookup(const Source &source,bool background,bool *refused=nullptr) {
        requested_=true;
        background=background && bool(worker_);
        if (refused) *refused=!background;
        try {
            auto &entry=entries_.try_emplace(&source,source).first->second;
            if (entry.image) {
                touch(entry);
                if (refused) *refused=false;
                return entry.image;
            }
            if (entry.request.refused()) {
                if (refused) *refused=true;
                return {};
            }
            if (entry.request.waiting(publication_)) return {};
            // A newly resident group can turn a blocked file into a free
            // alias. Otherwise retry only when enough unpinned space exists.
            if (entry.waiting_bytes && entry.waiting_revision==revision_ &&
                !plan(entry.waiting_bytes,background ? previous_ : unrestricted)) {
                if (background) entry.request.defer(publication_);
                ++stats.cache_pressure;
                ++stats.reject;
                return {};
            }
            entry.waiting_bytes=0;
            if (background) {
                if (entry.request.enqueue(publication_,[&] { return worker_->enqueue(source); })==Submission::full)
                    ++stats.queue_full;
                return {};
            }
            if (!finish(entry,read(source,false),unrestricted)) return {};
            if (refused) *refused=false;
            return entry.image;
        } catch (const std::bad_alloc &) {
            entries_.erase(&source);
            ++stats.cache_pressure;
            ++stats.reject;
            return {};
        }
    }

    // Empty display turns preserve the last visible set. Catch-up spends
    // multiple upload credits but advances retry time only once per call.
    void publish_ready(std::uint64_t intervals=1) {
        if (!intervals) return;
        ++publication_;
        if (!worker_) return;
        while (intervals--) {
            const auto through=requested_ ? frame_ : previous_;
            if (policy_.arrivals==Arrivals::next_frame) close_frame();
            const bool charged=worker_->drain_ready([&](const Source &source,Intake &&intake) {
                // Pending jobs never participate in the eviction list.
                auto &entry=entries_.at(&source);
                if (finish(entry,std::move(intake),through)) ++stats.streamed;
            });
            if (policy_.arrivals==Arrivals::completed_frame) close_frame();
            if (!charged) break;
        }
    }

    // An all-or-nothing startup set. Only shared_limit of the pinned bytes
    // competes with demand loads. Validation runs before any live mutation.
    template<class Sources,class Validate>
    const Source *prepare(const Sources &sources,std::size_t cap,std::size_t shared_limit,
                          bool checked_batch,Validate validate) requires(grouped) {
        if (!empty()) throw std::logic_error("replacement startup requires empty storage");
        ResidentBudget staged(cap,policy_);
        validate();
        for (const Source *source:sources) {
            auto intake=staged.read(*source,checked_batch);
            stats.dds_read_bytes+=intake.read_bytes;
            if (checked_batch && intake.error) std::rethrow_exception(intake.error);
            if (intake.error || !intake.image) return source;
            auto [it,inserted]=staged.entries_.try_emplace(source,*source);
            if (!inserted || !staged.admit(it->second,intake,unrestricted,true)) return source;
        }
        validate();
        entries_.swap(staged.entries_);
        storage_.index.swap(staged.storage_.index);
        ++revision_;
        stats.cachebytes=staged.stats.cachebytes;
        extra_=stats.cachebytes-std::min(stats.cachebytes,shared_limit);
        stats.load+=entries_.size();
        return nullptr;
    }

    // Intake may compare a full base against already admitted immutable
    // bytes instead of allocating. Startup credit cannot enlarge a single
    // demand admission beyond the configured budget.
    template<class Visit>
    Blocks match_stream(std::size_t bytes,Visit visit) const requires(grouped) {
        if (bytes>budget_) return {};
        return storage_.index.match_stream(bytes,visit);
    }
private:
    static constexpr std::uint64_t unrestricted=~std::uint64_t{};
    const std::size_t budget_;
    const ResidencyPolicy policy_;
    const Report report_;
    std::size_t extra_{};
    std::uint64_t revision_{},publication_{},clock_{},frame_{},previous_{};
    bool requested_{};
    Storage storage_;
    std::unordered_map<const Source *,Entry> entries_;
    ResidentOrder<Node> order_;
    std::unique_ptr<Worker<Source,Intake>> worker_;

    void close_frame() noexcept {
        if (!requested_) return;
        previous_=frame_;
        frame_=clock_;
        requested_=false;
    }
    void touch(Entry &entry) noexcept {
        if constexpr (grouped) {
            if (entry.payload->startup_resident) return;
            entry.payload->used=++clock_;
            order_.touch(*entry.payload);
        } else {
            entry.used=++clock_;
            order_.touch(entry);
        }
    }
    std::optional<std::size_t> cost(const Node &node,std::uint64_t through) const {
        if (node.used>through) return {};
        const auto free=[](const Entry &entry) { return entry.image.use_count()==1; };
        if constexpr (grouped) {
            if (node.evictable(free)) return node.bytes;
        } else if (free(node)) return node.bytes;
        if (policy_.pinned==Pinned::skip) return 0;
        return {};
    }
    std::optional<EvictionPlan> plan(std::size_t bytes,std::uint64_t through) const {
        return order_.plan(budget_,stats.cachebytes-extra_,bytes,[&](const Node &node) {return cost(node,through);});
    }
    std::size_t retire(Node &node) {
        const auto bytes=node.bytes;
        if constexpr (grouped) {
            const auto held=node.users.back()->payload;
            storage_.index.erase(held);
            stats.evict+=held->users.size();
            while (!held->users.empty()) entries_.erase(held->users.back()->source);
        } else {
            entries_.erase(node.source);
            ++stats.evict;
        }
        stats.cachebytes-=bytes;
        ++revision_;
        return bytes;
    }
    Intake read(const Source &source,bool checked_batch) const {
        const auto fits=[&](std::size_t bytes) { return bool(plan(bytes,unrestricted)); };
        if constexpr (grouped) return Intake::read(source,fits,this,checked_batch);
        else return Intake::read(source,fits);
    }
    bool admit(Entry &entry,Intake &intake,std::uint64_t through,bool startup=false) {
        const auto bytes=intake.bytes;
        if (!intake.image || !bytes || bytes>budget_) return false;
        // Reserve every allocation before committing a single victim. Direct
        // images need only the stable request node already in the directory.
        const auto commit=[&](const EvictionPlan &proof) {
            order_.commit(proof,[&](const Node &node) { return cost(node,through); },
                          [&](Node &node) { return retire(node); });
            stats.cachebytes+=bytes;
            ++revision_;
        };
        if constexpr (grouped) {
            static_assert(std::is_nothrow_copy_assignable_v<Blocks>);
            auto group=storage_.index.match(intake.image->blocks,intake.digest);
            if (group) group->reserve_user();
            else {
                const auto proof=plan(bytes,through);
                if (!proof) return false;
                group=storage_.index.create(intake.image->blocks,intake.digest);
                group->startup_resident=startup;
                group->bytes=bytes;
                commit(*proof);
            }
            group->attach(entry);
            intake.image->blocks=group->blocks;
            entry.payload=std::move(group);
        } else {
            const auto proof=plan(bytes,through);
            if (!proof) return false;
            commit(*proof);
            entry.bytes=bytes;
        }
        entry.image=std::move(intake.image);
        touch(entry);
        return true;
    }
    bool finish(Entry &entry,Intake intake,std::uint64_t through) {
        stats.dds_read_bytes+=intake.read_bytes;
        const auto notify=[&](Notice notice) {
            if (report_) report_(*entry.source,notice,stats);
        };
        const auto failure=entry.request.complete(publication_,intake.error,[&](Failure kind,const char *message) {
            const bool io=kind==Failure::io;
            ++(io ? stats.io_errors : stats.bad_dds);
            notify({io ? LoadEvent::io : LoadEvent::invalid,message});
        });
        if (failure==Failure::none) {
            if (intake.bytes>budget_) {
                entry.request.refuse();
                ++stats.over_budget;
                ++stats.reject;
                notify({LoadEvent::over_budget,nullptr,nullptr,intake.bytes,budget_});
                return false;
            }
            try {
                if (admit(entry,intake,through)) {
                    ++stats.load;
                    notify({LoadEvent::loaded,nullptr,entry.image.get(),intake.bytes});
                    return true;
                }
                if (policy_.pressure==PressureRetry::next_publication) entry.request.defer(publication_);
                else {
                    entry.waiting_bytes=intake.bytes;
                    entry.waiting_revision=revision_;
                }
                ++stats.cache_pressure;
                ++stats.reject;
                return false;
            } catch (const std::bad_alloc &) {
                entry.request.defer(publication_);
            }
        }
        ++stats.reject;
        if (failure==Failure::none || failure==Failure::allocation) {
            ++stats.cache_pressure;
            if (policy_.pressure==PressureRetry::when_reclaimable) entries_.erase(entry.source);
        }
        return false;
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

// Address-derived keys may be reused after retirement. Validate against the
// original control block without acquiring another strong image reference.
template<class Key,class Value,class Owner,class Hash,std::size_t Capacity>
class LeaseMemo {
    struct Record {
        std::weak_ptr<const Owner> owner;
        Value value{};
        bool matches(const std::shared_ptr<const Owner> &current) const noexcept {
            return !owner.owner_before(current) && !current.owner_before(owner);
        }
    };
    ResidentMemo<Key,Record,Hash,Capacity> records_;
public:
    void clear() noexcept { records_.clear(); }
    Value *find(const Key &key,const std::shared_ptr<const Owner> &owner) {
        auto *record=records_.find(key);
        return record && record->matches(owner) ? &record->value : nullptr;
    }
    Value &get(const Key &key,const std::shared_ptr<const Owner> &owner) {
        auto &record=records_.get(key);
        if (!record.matches(owner)) record={owner,{}};
        return record.value;
    }
};

} // namespace ps2::renderer::gpu::replacement
