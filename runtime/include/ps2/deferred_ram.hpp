#pragma once
#include "ram_layout.hpp"
#include "ram_snapshot.hpp"
#include <atomic>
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

inline void ram_observe(std::uint32_t at,std::size_t bytes) {
    if(deferred_ram::pending.load(std::memory_order_relaxed)) [[unlikely]]
        deferred_ram::access(at,bytes,false);
}
inline void ram_overwrite(std::uint32_t at,std::size_t bytes) {
    if(deferred_ram::pending.load(std::memory_order_relaxed)) [[unlikely]]
        deferred_ram::access(at,bytes,true);
}
void publish_device_ram(std::uint32_t at,std::size_t bytes,std::shared_ptr<const DeviceRamBytes> source);
// A full state replacement can fail before writing any bytes. Keep the
// device-owned values until the reader commits the complete RAM image.
template<class Write>
inline void replace_ram_image(Write write) {
    auto *owner=deferred_ram::current();
    write(g_ram,kRamSize);
    if(owner)deferred_ram::discard(*owner);
}
namespace ram_policy {
// A validated, nonempty span may cover only one byte of its last page.
// The mapping selects subscriptions (all stores or copy readback only).
template<unsigned Shift>
inline bool any_write_page(std::uint32_t at, std::uint32_t bytes, auto observed) {
    assert(bytes && at < kRamSize && bytes <= kRamSize - at);
    const auto last = (at + bytes - 1) >> Shift;
    for (auto page = at >> Shift; page <= last; ++page)
        if (observed(page)) return true;
    return false;
}
inline bool group_ipu_writes() { return true; }
inline std::size_t available_prefix(std::uint32_t at, std::size_t limit) {
    if (deferred_ram::pending.load(std::memory_order_acquire)) [[unlikely]] {
        if (auto *owner = deferred_ram::current())
            return deferred_ram::prefix(*owner, at, at + static_cast<std::uint32_t>(limit));
    }
    return limit;
}
inline void published(std::uint32_t, unsigned, const char *) {}
} // namespace ram_policy

inline void ram_observe_pointer(const void *p,std::size_t bytes,bool overwrite=false) {
    if(!deferred_ram::pending.load(std::memory_order_relaxed))return;
    const auto address=reinterpret_cast<std::uintptr_t>(p);
    const auto base=reinterpret_cast<std::uintptr_t>(g_ram);
    if(address>=base && address-base<kRamSize)
        deferred_ram::access(static_cast<std::uint32_t>(address-base),bytes,overwrite);
}
#define PS2_RAM ram_access_all()
#define PS2_SPR g_spr

void move_ram(std::uint32_t to, std::uint32_t from, std::uint32_t bytes, const char *via = "move");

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
