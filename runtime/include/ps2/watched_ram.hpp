#pragma once
#include "ram_layout.hpp"
#include "ram_snapshot.hpp"

namespace ps2 {
extern bool g_watch_on;
void watch_store(std::uint32_t a, const void *value, std::uint32_t bytes, const char *via);
void watch_span(std::uint32_t a, std::uint32_t n, const char *via);
void init_watch();

namespace ram_policy {
inline std::size_t available_prefix(std::uint32_t, std::size_t limit) { return limit; }
inline std::optional<OwnedRamSnapshot> snapshot(std::uint32_t, std::size_t) { return {}; }
inline void written(std::uint32_t, unsigned) {}
inline void published(std::uint32_t at, unsigned bytes, const char *via) {
    if (g_watch_on) [[unlikely]] watch_span(at, bytes, via);
}
inline bool group_spr_writes(std::uint32_t, std::uint32_t) { return !g_watch_on; }
inline bool group_ipu_writes() { return !g_watch_on; }
} // namespace ram_policy

inline void move_ram(std::uint32_t to, std::uint32_t from, std::uint32_t bytes, const char *via = "move") {
    assert(to <= kRamSize && from <= kRamSize && bytes <= kRamSize - std::max(to, from));
    if (!bytes) return;
    std::memmove(g_ram + to, g_ram + from, bytes);
    ram_policy::published(to, bytes, via);
}

// Watches describe the host's address filters, not values from the old timeline.
// Direct RAM has no pending device projections to retire on replacement.
template<class Write>
inline void replace_ram_image(Write write) {
    write(g_ram, kRamSize);
}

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
inline void ram_observe_pointer(const void *, std::size_t, bool = false) {}
} // namespace ps2
