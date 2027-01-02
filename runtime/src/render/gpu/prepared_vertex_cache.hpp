#pragma once

#include "native_recording_upload.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace ps2::renderer::gpu::hw {

// A replay page can become immutable after its prepared rows recur. Moving
// its owner out of writable makes later upload reservations unable to replace
// those bytes. Receipts name a reservation, not a recycled buffer address.
struct PreparedVertexPages {
    using Receipt=NativeUploadSlab::Receipt;
    using Publication=NativeUploadSlab::Publication;
    struct Resident {
        NativeUploadBuffer storage;
        std::uint64_t generation{},capacity{},used{};
    };
    struct Run {
        std::vector<std::uint64_t> rows;
        Receipt upload;
        std::uint64_t used{},recording{};
    };
    static constexpr unsigned run_ways=4,run_sets=64;
    std::array<NativeUploadBuffer,3> writable;
    std::array<Publication,3> publications;
    std::vector<Resident> resident;
    std::array<Run,run_ways*run_sets> runs;
    std::uint64_t resident_bytes{},run_bytes{},promotions{},reused_bytes{};
};

// One cache per renderer. The device owner can reset its page pool separately
// from the CPU recipes. Queued draws own immutable rows; GPU receipts name an
// entire ordered run, not an individual mesh. Rows supplies vertices (a vector
// of trivially copyable values), a uint64_t identity and its payload bytes().
template<class Mesh,class Key,class Rows,std::uint16_t Capacity>
class PreparedVertexCache {
    using Vertex=typename decltype(Rows::vertices)::value_type;
    static_assert(std::is_trivially_copyable_v<Vertex> && Capacity>=2);
    static_assert(std::is_nothrow_copy_assignable_v<Key>);
    using Index=std::uint16_t;
    static constexpr Index capacity=Capacity,bucket_count=capacity/2,none=capacity;
    PreparedVertexPages &pages_;
    const std::uint64_t retained_limit;
    struct Entry {
        std::weak_ptr<const Mesh> mesh;
        const Mesh *address{};
        Key key{};
        std::shared_ptr<Rows> rows;
        std::size_t retained{};
        std::uint64_t hash{};
        Index hash_previous=none,hash_next=none,previous=none,next=none;
        bool ready{};
    };
    // Probation owns no geometry. Cold meshes stay on the ordinary path
    // and cannot evict useful prepared rows. All slots share one FIFO:
    // a crowded bucket must not reject a recurring mesh forever.
    // A full hash collision can only admit extra preparation, never reuse
    // another key's rows.
    struct Observation {
        std::uint64_t hash{},recording{};
        Index previous=none,next=none;
    };
    std::array<Observation,capacity> observations_{};
    std::array<Index,capacity> observation_buckets_=[] {
        std::array<Index,capacity> heads;heads.fill(none);return heads;
    }();
    Index next_observation_{};
    std::unique_ptr<Entry[]> entries_;
    std::array<Index,bucket_count> buckets_;
    Index free_{},newest_=none,oldest_=none;
    std::size_t retained_{};
    std::uint64_t serial_{},row_identity_{};
    static Index bucket(std::uint64_t hash) { return (hash^(hash>>32))%bucket_count; }
    bool recurring(std::uint64_t hash,std::uint64_t recording) {
        assert(recording);
        const auto head=(hash^(hash>>32))%observation_buckets_.size();
        for(auto index=observation_buckets_[head];index!=none;index=observations_[index].next) {
            auto &seen=observations_[index];
            if(seen.hash==hash) {
                const bool repeated=seen.recording!=recording;
                seen.recording=recording;
                return repeated;
            }
        }
        const auto index=next_observation_;
        next_observation_=(index+1)%observations_.size();
        auto &slot=observations_[index];
        if(slot.recording) {
            const auto prior=(slot.hash^(slot.hash>>32))%observation_buckets_.size();
            if(slot.previous!=none)observations_[slot.previous].next=slot.next;
            else observation_buckets_[prior]=slot.next;
            if(slot.next!=none)observations_[slot.next].previous=slot.previous;
        }
        slot={hash,recording,none,observation_buckets_[head]};
        if(slot.next!=none)observations_[slot.next].previous=index;
        observation_buckets_[head]=index;
        return false;
    }
    void unlink_recent(Index index) {
        auto &entry=entries_[index];
        if(entry.previous!=none)entries_[entry.previous].next=entry.next;
        else newest_=entry.next;
        if(entry.next!=none)entries_[entry.next].previous=entry.previous;
        else oldest_=entry.previous;
        entry.previous=entry.next=none;
    }
    void link_recent(Index index) {
        auto &entry=entries_[index];
        entry.previous=none;entry.next=newest_;
        if(newest_!=none)entries_[newest_].previous=index;
        else oldest_=index;
        newest_=index;
    }
    void unlink(Index index) {
        auto &entry=entries_[index];
        if(entry.hash_previous!=none)entries_[entry.hash_previous].hash_next=entry.hash_next;
        else buckets_[bucket(entry.hash)]=entry.hash_next;
        if(entry.hash_next!=none)entries_[entry.hash_next].hash_previous=entry.hash_previous;
        entry.hash_previous=entry.hash_next=none;
        unlink_recent(index);
    }
    void discard(Index index) {
        unlink(index);
        auto &entry=entries_[index];
        retained_-=entry.retained;entry=Entry{};
        entry.hash_next=free_;free_=index;
    }
    void touch(Index index) {
        if(newest_!=index) {unlink_recent(index);link_recent(index);}
    }
    void evict_resident() {
        const auto oldest=std::ranges::min_element(pages_.resident,{},&PreparedVertexPages::Resident::used);
        pages_.resident_bytes-=oldest->capacity;
        pages_.resident.erase(oldest);
    }
    void trim() {
        while(!pages_.resident.empty() && retained_+pages_.run_bytes+pages_.resident_bytes>retained_limit)
            evict_resident();
        while(retained_+pages_.run_bytes>retained_limit) {
            assert(oldest_!=none);
            discard(oldest_);
        }
    }

    bool promote(std::size_t slot) {
        auto &publication=pages_.publications[slot];
        if(!pages_.writable[slot] || !publication.bytes)return false;
        const auto required=retained_+pages_.run_bytes+publication.capacity;
        if(required>retained_limit)return false;
        while(required+pages_.resident_bytes>retained_limit)evict_resident();
        // Copy the owner before removing the writable slot. An allocation
        // failure leaves its sealed publication available for another try.
        pages_.resident.push_back({pages_.writable[slot],publication.generation,publication.capacity,++serial_});
        pages_.resident_bytes+=publication.capacity;++pages_.promotions;
        pages_.writable[slot].reset();publication={};
        return true;
    }
    NativeBufferSlice reuse(const PreparedVertexPages::Receipt &receipt,NativeUploadSlab &recording,
                            bool recurring) {
        if(!receipt.generation)return {};
        const auto reused=[&](auto buffer) {
            pages_.reused_bytes+=receipt.size;
            return NativeBufferSlice{buffer,receipt.offset,receipt.size};
        };
        // A recording can use its own unsealed rows without pinning a page.
        // A second slab on the same encoder is not a new recording either.
        if(const auto slice=recording.reuse(receipt);slice.buffer)return reused(slice.buffer);
        for(auto &page:pages_.resident)if(page.generation==receipt.generation) {
            page.used=++serial_;
            return reused(page.storage.get());
        }
        for(std::size_t i=0;i<pages_.writable.size();++i) {
            const auto &publication=pages_.publications[i];
            if(publication.generation!=receipt.generation || receipt.offset>publication.bytes ||
               receipt.size>publication.bytes-receipt.offset)continue;
            if(!recurring)return reused(pages_.writable[i].get());
            if(promote(i))return reused(pages_.resident.back().storage.get());
        }
        return {};
    }
public:
    PreparedVertexCache(PreparedVertexPages &pages,std::uint64_t budget)
        :pages_(pages),retained_limit(budget) {}
    PreparedVertexCache(const PreparedVertexCache &)=delete;

    struct Usage {std::uint64_t cpu_bytes,resident_bytes,run_bytes,resident_pages,promotions,reused_bytes;};
    Usage usage() const {
        return {retained_,pages_.resident_bytes,pages_.run_bytes,pages_.resident.size(),pages_.promotions,pages_.reused_bytes};
    }
    // Hashes only narrow the search. Check both ownership and pointer:
    // separate owners can reuse an address and aliasing owners can name
    // different meshes. Build fills the vertex vector only on admission.
    template<class Build>
    std::shared_ptr<const Rows> acquire(const std::shared_ptr<const Mesh> &mesh,const Key &key,
            std::uint64_t hash,std::uint64_t recording,Build build) {
        const auto head=bucket(hash);
        Index index=entries_ ? buckets_[head] : none;
        for(;index!=none;index=entries_[index].hash_next) {
            auto &entry=entries_[index];
            if(entry.hash==hash && entry.key==key && entry.address==mesh.get() &&
               !entry.mesh.owner_before(mesh) && !mesh.owner_before(entry.mesh)) {
                touch(index);
                if(entry.ready)return entry.rows;
                break; // a previous failed build must retry, not cache failure
            }
        }
        if(index==none) {
            if(!recurring(hash,recording))return {};
            if (!entries_) {
                entries_=std::make_unique<Entry[]>(capacity);
                buckets_.fill(none);
                for(Index i=0;i<capacity;++i)entries_[i].hash_next=i+1;
            }
            if(free_!=none) {index=free_;free_=entries_[index].hash_next;}
            else {index=oldest_;unlink(index);}
            auto &entry=entries_[index];
            entry.mesh=mesh;entry.address=mesh.get();entry.key=key;entry.hash=hash;
            entry.hash_previous=none;entry.hash_next=buckets_[head];
            if(entry.hash_next!=none)entries_[entry.hash_next].hash_previous=index;
            buckets_[head]=index;link_recent(index);
        }
        auto &entry=entries_[index];
        // Keep a failed key indexed for retry, but release any partial build.
        // Never rewrite old rows while a queued reader still owns them.
        entry.ready=false;
        retained_-=entry.retained;entry.retained=0;
        try {
            if(!entry.rows || entry.rows.use_count()!=1)entry.rows=std::make_shared<Rows>();
            if(!(entry.rows->identity=++row_identity_))throw std::runtime_error("Prepared row identity exhausted");
            build(entry.rows->vertices);
        } catch(...) {
            entry.rows.reset();
            throw;
        }
        entry.retained=entry.rows->vertices.capacity()*sizeof(Vertex);
        retained_+=entry.retained;
        entry.ready=true;
        auto lease=entry.rows; // trim can evict even the newest row
        trim();
        return lease;
    }

    // The recorder can accumulate these facts while forming the run. Ordered
    // row identities, including duplicates, remain authoritative on a hit.
    struct RunKey {
        std::uint64_t hash=14695981039346656037ull,bytes{};
        void append(const Rows &rows) {
            hash=(hash^rows.identity)*1099511628211ull;
            bytes+=rows.bytes();
        }
    };
    template<class Input>
    NativeBufferSlice upload(std::size_t count,const Input &input,RunKey run={}) {
        assert(count);
        auto &recording=*input(0).recording;
        if(!run.bytes)for(std::size_t i=0;i<count;++i)run.append(*input(i).rows);
        assert(recording.fits_page(run.bytes));
        const auto write=[&](std::byte *out) {
            auto remaining=run.bytes;
            for(std::size_t i=0;i<count;++i) {
                const auto &value=input(i);
                assert(value.recording==&recording);
                const auto &vertices=value.rows->vertices;
                const auto bytes=vertices.size()*sizeof(Vertex);
                if(bytes>remaining)throw std::logic_error("Prepared vertex run exceeds its reservation");
                std::memcpy(out,vertices.data(),bytes);out+=bytes;remaining-=bytes;
            }
            if(remaining)throw std::logic_error("Incomplete prepared vertex run");
        };
        const auto hash=run.hash;
        auto *set=pages_.runs.data()+((hash^(hash>>32))%PreparedVertexPages::run_sets)*PreparedVertexPages::run_ways;
        auto *entry=set;
        bool hit=false;
        for(unsigned i=0;i<PreparedVertexPages::run_ways;++i) {
            auto &candidate=set[i];
            if(candidate.used && candidate.rows.size()==count) {
                bool equal=true;
                for(std::size_t j=0;j<count && equal;++j)equal=candidate.rows[j]==input(j).rows->identity;
                if(equal) {entry=&candidate;hit=true;break;}
            }
            if(!candidate.used || (entry->used && candidate.used<entry->used))entry=&candidate;
        }
        const bool recurring=hit && entry->recording!=recording.recording();
        if(hit) {
            if(const auto slice=reuse(entry->upload,recording,recurring);slice.buffer) {
                entry->used=++serial_;entry->recording=recording.recording();
                return slice;
            }
        } else {
            const auto old=entry->rows.capacity()*sizeof(std::uint64_t);
            // Very small budgets may not even fit the run index. Stream the
            // bytes without a receipt rather than evicting unrelated readers.
            if(count>(retained_limit-(pages_.run_bytes-old))/sizeof(std::uint64_t))
                return recording.append(run.bytes,run.bytes,write);
            entry->rows.resize(count);
            pages_.run_bytes=pages_.run_bytes-old+entry->rows.capacity()*sizeof(std::uint64_t);
            entry->upload={};entry->used=0;
            if(pages_.run_bytes>retained_limit) { // vector growth can exceed count
                pages_.run_bytes-=entry->rows.capacity()*sizeof(std::uint64_t);
                *entry={};
                return recording.append(run.bytes,run.bytes,write);
            }
            for(std::size_t i=0;i<count;++i)entry->rows[i]=input(i).rows->identity;
            trim();
        }
        const auto slice=recording.append(run.bytes,run.bytes,write);
        entry->upload=recording.receipt(slice);entry->used=++serial_;entry->recording=recording.recording();
        if(recurring)recording.mark_reused();
        return slice;
    }
    void promote_ready() {
        for(std::size_t i=0;i<pages_.writable.size();++i)
            if(pages_.publications[i].reused)promote(i);
    }
};
} // namespace ps2::renderer::gpu::hw
