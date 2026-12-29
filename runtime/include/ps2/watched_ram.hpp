#pragma once
#include "ram_layout.hpp"
#include "ram_snapshot.hpp"

namespace ps2 {
extern bool g_watch_on;
void watch_store(std::uint32_t a, const void *value, std::uint32_t bytes, const char *via);
void watch_span(std::uint32_t a, std::uint32_t n, const char *via);
void init_watch();

namespace ram_policy {
inline bool group_spr_writes(std::uint32_t, std::uint32_t) { return !g_watch_on; }
inline bool group_ipu_writes() { return !g_watch_on; }
} // namespace ram_policy

// Device or host storage, never an overlapping EE source. The producer
// admits/clips the transfer first. The synchronous mapping completes these writes synchronously:
// publish directly into RAM before the producer can signal completion.
inline void copy_to_ram(std::uint32_t address, const void *data, std::size_t bytes, const char *via = "copy") {
    const auto at = address & (kRamSize - 1);
    assert(bytes <= kRamSize - at);
    if (!bytes) return;
    std::memcpy(g_ram + at, data, bytes);
    if (g_watch_on) [[unlikely]] watch_span(address, static_cast<std::uint32_t>(bytes), via);
}

// Synchronous EE RAM mapping. Callers supply a physical offset and exact
// length, following the same access contract as a deferred device mapping.
inline std::uint8_t *ram_access_all() { return g_ram; }
inline std::uint8_t *ram_access_range(std::uint32_t at, std::size_t) { return g_ram + at; }
inline void fill_ram(std::uint32_t at, int value, std::size_t bytes) {
    assert(at <= kRamSize && bytes <= kRamSize - at);
    if (!bytes) return;
    std::memset(g_ram + at, value, bytes);
    if (g_watch_on) [[unlikely]] watch_span(at, static_cast<std::uint32_t>(bytes), "fill");
}
template <typename T>
inline void store_ram(std::uint32_t at, T value) { copy_to_ram(at, &value, sizeof value, "store"); }

template <typename T>
inline void before_ee_store(std::uint32_t at, const T &value, const char *via = "store") {
    if (g_watch_on && at < kRamSize) [[unlikely]] {
        const T sample = value;
        watch_store(at, &sample, sizeof sample, via);
    }
}

// CPU reads already see every completed write in this mapping.
inline void ram_observe(std::uint32_t, std::size_t) {}
inline void ram_overwrite(std::uint32_t, std::size_t) {}
inline std::optional<OwnedRamSnapshot> snapshot_deferred_ram_region(std::uint32_t, std::size_t) { return {}; }
inline void ram_observe_pointer(const void *, std::size_t, bool = false) {}
} // namespace ps2
