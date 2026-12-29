#pragma once
#include "ram_layout.hpp"
#include "ram_snapshot.hpp"
#include <atomic>
#include <string_view>
#include <utility>

// The adapter supplies the write observer. Device publication and lifetime
// belong to the EE, including deferred reads and overlapping transfers.
namespace ps2 {

// RAM belongs to the EE owner, including a device-produced write that has
// logically completed but has not yet been observed by a CPU reader. A
// pending writer owns its inputs; only EE may materialize its bytes.
// Direct/raw borrows are conservative whole-image observations. Code that
// knows its accessed interval uses ram_access_range instead.
class ProjectedRam;
namespace deferred_ram {
inline std::atomic<bool> pending{false};

// Only the EE owner has a pointer while device values are live.
inline constinit thread_local ProjectedRam *active{};

[[noreturn,gnu::noinline]] inline void wrong_owner() {
    throw std::logic_error("guest RAM publication or observation crossed its EE owner");
}
inline ProjectedRam *current() {
    auto *owner=active;
    if(!owner && pending.load(std::memory_order_acquire)) [[unlikely]] wrong_owner();
    return owner;
}
void access(std::uint32_t at,std::size_t bytes,bool overwrite);
void discard(ProjectedRam &owner);
std::size_t prefix(ProjectedRam &owner,std::uint32_t at,std::uint32_t end);
}

inline const void *ram_identity() noexcept {return g_ram;}
inline void ram_observe(std::uint32_t at,std::size_t bytes) {
    if(deferred_ram::pending.load(std::memory_order_relaxed)) [[unlikely]]
        deferred_ram::access(at,bytes,false);
}
inline void ram_overwrite(std::uint32_t at,std::size_t bytes) {
    if(deferred_ram::pending.load(std::memory_order_relaxed)) [[unlikely]]
        deferred_ram::access(at,bytes,true);
}
void publish_device_ram(std::uint32_t at,std::size_t bytes,std::shared_ptr<const DeviceRamBytes> source);
inline void ram_observe_all() {ram_observe(0,kRamSize);}
// A full state replacement can fail before writing any bytes. Keep the
// device-owned values until the reader commits the complete RAM image.
template<class Write>
inline void replace_ram_image(Write write) {
    auto *owner=deferred_ram::current();
    write(g_ram,kRamSize);
    if(owner)deferred_ram::discard(*owner);
}
inline std::uint8_t *ram_access_all() {
    ram_observe_all();
    return g_ram;
}
inline std::uint8_t *ram_access_range(std::uint32_t at,std::size_t bytes) {
    ram_observe(at,bytes);
    return g_ram+at;
}

std::optional<OwnedRamSnapshot> snapshot_deferred_ram_region(std::uint32_t at,std::size_t bytes);
// A speculative scan may end before the first deferred device write.
// Only the EE owner may borrow these bytes while a logical write is pending.
inline std::span<const std::uint8_t> ram_uncontended_span(std::uint32_t at,std::size_t limit) {
    if(at>=kRamSize || !limit)return {};
    limit=std::min(limit,std::size_t(kRamSize-at));
    if(deferred_ram::pending.load(std::memory_order_acquire)) [[unlikely]] {
        auto *owner=deferred_ram::current();
        if(!owner)return {g_ram+at,limit};
        limit=deferred_ram::prefix(*owner,at,at+static_cast<std::uint32_t>(limit));
    }
    return {g_ram+at,limit};
}
// Read a bounded guest path without joining a device write after its NUL.
inline std::string_view ram_c_string(std::uint32_t at,std::size_t limit) {
    if(at>=kRamSize || !limit)return {};
    limit=std::min(limit,std::size_t(kRamSize-at));
    const auto *start=reinterpret_cast<const char *>(g_ram+at);
    std::size_t scanned=0;
    while(scanned<limit) {
        const auto here=at+static_cast<std::uint32_t>(scanned);
        const auto span=ram_uncontended_span(here,limit-scanned);
        if(span.empty()) {
            // The next byte is a real observation. Later overlapping writes
            // can still change the suffix, so rescan its boundaries afterward.
            if(!*ram_access_range(here,1))return {start,scanned};
            ++scanned;
        } else {
            if(const auto *nul=static_cast<const char *>(std::memchr(span.data(),0,span.size())))
                return {start,nul};
            scanned+=span.size();
        }
    }
    return {};
}
// Authenticate a bounded source span without observing unrelated pending
// device writes. This is the original byte-order FNV-1a used by source proofs.
inline std::uint32_t ram_source_hash(std::uint32_t at,std::size_t bytes) {
    assert(at <= kRamSize && bytes <= kRamSize-at);
    const auto *source=ram_access_range(at,bytes);
    std::uint32_t hash=2166136261u;
    for(std::size_t i=0;i<bytes;++i)hash=(hash^source[i])*16777619u;
    return hash;
}
inline void ram_observe_pointer(const void *p,std::size_t bytes,bool overwrite=false) {
    if(!deferred_ram::pending.load(std::memory_order_relaxed))return;
    const auto address=reinterpret_cast<std::uintptr_t>(p);
    const auto base=reinterpret_cast<std::uintptr_t>(g_ram);
    if(address>=base && address-base<kRamSize)
        deferred_ram::access(static_cast<std::uint32_t>(address-base),bytes,overwrite);
}
#define PS2_RAM ram_access_all()
#define PS2_SPR g_spr

void move_ram(std::uint32_t to,std::uint32_t from,std::uint32_t bytes);
// A producer keeps its original admission, clipping, scheduling and completion
// policy. Publish only the physical span it is actually about to write, after
// staging has succeeded and before any callback/ACK can consume the new bytes.
inline void copy_to_ram(std::uint32_t at, const void *data, std::size_t bytes, const char * /*via*/ = "copy") {
    assert(at <= kRamSize && bytes <= kRamSize - at);
    if (!bytes) return;
    const auto source=reinterpret_cast<std::uintptr_t>(data)-reinterpret_cast<std::uintptr_t>(g_ram);
    if(source<kRamSize && bytes<=kRamSize-source) {
        move_ram(at,static_cast<std::uint32_t>(source),static_cast<std::uint32_t>(bytes));
        return;
    }
    ram_observe_pointer(data,bytes);
    ram_overwrite(at,bytes);
    ram_policy::written(at, static_cast<unsigned>(bytes));
    std::memcpy(g_ram + at, data, bytes);
}

inline void fill_ram(std::uint32_t at, int value, std::size_t bytes) {
    assert(at <= kRamSize && bytes <= kRamSize - at);
    if (!bytes) return;
    ram_overwrite(at,bytes);
    ram_policy::written(at, static_cast<unsigned>(bytes));
    std::memset(g_ram + at, value, bytes);
}

template <typename T>
inline void store_ram(std::uint32_t at, T value) { copy_to_ram(at, &value, sizeof value); }

// Native source proofs observe RAM writes; scratchpad is ordinary EE memory.
inline void note_ram_write(std::uint32_t a, unsigned bytes) {
    if (a < kRamSize) {
        ram_overwrite(a,bytes);
        ram_policy::written(a,bytes);
    }
}

template<class T>
inline void before_ee_store(std::uint32_t at, const T &, const char *) {
    note_ram_write(at, sizeof(T));
}
} // namespace ps2
