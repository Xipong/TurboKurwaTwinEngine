#pragma once

// Include after the RAM mapping. Read barriers observe exactly the bytes
// requested. A scalar store skips the read barrier for its destination.
#include "ram_layout.hpp"
#include <string_view>

namespace ps2 {

namespace ram_policy {
// CPU saves and SPR DMA may bypass individual stores only for one complete
// physical span. Check ownership without materializing device bytes, then
// consult the mapping's observer for exactly that span.
inline bool group_ram_writes(std::uint32_t at, std::uint32_t bytes) {
    return bytes && at < kRamSize && bytes <= kRamSize - at &&
           available_prefix(at, bytes) == bytes && !observes_stores(at, bytes);
}
} // namespace ram_policy

inline const void *ram_identity() noexcept {return g_ram;}
inline void ram_observe_all() {ram_observe(0,kRamSize);}
inline std::uint8_t *ram_access_all() {
    ram_observe_all();
    return g_ram;
}
inline std::uint8_t *ram_access_range(std::uint32_t at,std::size_t bytes) {
    ram_observe(at,bytes);
    return g_ram+at;
}

// Snapshots always use a physical interval. The absence of pending device
// data does not turn an out-of-range request into a valid observation.
inline std::optional<OwnedRamSnapshot> snapshot_deferred_ram_region(std::uint32_t at, std::size_t bytes) {
    if (at > kRamSize || bytes > kRamSize - at) throw std::out_of_range("invalid guest RAM snapshot");
    return ram_policy::snapshot(at, bytes);
}

// A speculative scan may end before the first deferred device write.
// Only the EE owner may borrow these bytes while a logical write is pending.
inline std::span<const std::uint8_t> ram_uncontended_span(std::uint32_t at,std::size_t limit) {
    if(at>=kRamSize || !limit)return {};
    limit=std::min(limit,std::size_t(kRamSize-at));
    limit = ram_policy::available_prefix(at, limit);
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

// A producer keeps its original admission, clipping, scheduling and completion
// policy. Publish only the physical span it is actually about to write, after
// staging has succeeded and before any callback/ACK can consume the new bytes.
inline void copy_to_ram(std::uint32_t at, const void *data, std::size_t bytes, const char *via = "copy") {
    assert(at <= kRamSize && bytes <= kRamSize - at);
    if (!bytes) return;
    const auto source=reinterpret_cast<std::uintptr_t>(data)-reinterpret_cast<std::uintptr_t>(g_ram);
    if(source<kRamSize && bytes<=kRamSize-source) {
        move_ram(at,static_cast<std::uint32_t>(source),static_cast<std::uint32_t>(bytes),via);
        return;
    }
    ram_observe_pointer(data,bytes);
    ram_overwrite(at,bytes);
    ram_policy::written(at, static_cast<unsigned>(bytes));
    std::memcpy(g_ram + at, data, bytes);
    ram_policy::published(at, static_cast<unsigned>(bytes), via);
}

inline void fill_ram(std::uint32_t at, int value, std::size_t bytes) {
    assert(at <= kRamSize && bytes <= kRamSize - at);
    if (!bytes) return;
    ram_overwrite(at,bytes);
    ram_policy::written(at, static_cast<unsigned>(bytes));
    std::memset(g_ram + at, value, bytes);
    ram_policy::published(at, static_cast<unsigned>(bytes), "fill");
}

template <typename T>
inline void store_ram(std::uint32_t at, T value) { copy_to_ram(at, &value, sizeof value, "store"); }

std::uint8_t slow_ld8(std::uint32_t a);
std::uint16_t slow_ld16(std::uint32_t a);
std::uint32_t slow_ld32(std::uint32_t a);
std::uint64_t slow_ld64(std::uint32_t a);
void slow_ld128(std::uint32_t a, Reg128 &out);
void slow_st8(std::uint32_t a, std::uint8_t v);
void slow_st16(std::uint32_t a, std::uint16_t v);
void slow_st32(std::uint32_t a, std::uint32_t v);
void slow_st64(std::uint32_t a, std::uint64_t v);
void slow_st128(std::uint32_t a, const Reg128 &v);

namespace ram_detail {
template <typename T>
inline T *fast_unchecked(std::uint32_t a) {
    if (a < kRamSize) [[likely]] return reinterpret_cast<T *>(g_ram+a);
    if ((a >> 14) == (kScratchpadBase >> 14)) {
        const auto offset=a & (kScratchpadSize - 1);
        return reinterpret_cast<T *>(g_spr+offset);
    }
    return nullptr;
}

template <typename T>
inline T load_unchecked(const void *p) {
    T v;
    std::memcpy(&v,p,sizeof v);
    return v;
}
template <typename T>
inline void store_unchecked(void *p,T v) {std::memcpy(p,&v,sizeof v);}
} // namespace ram_detail

template <typename T>
inline T *fast(std::uint32_t a,std::size_t bytes=sizeof(T)) {
    if(a<kRamSize)ram_observe(a,bytes);
    return ram_detail::fast_unchecked<T>(a);
}
template <typename T>
inline T load(const void *p) {
    ram_observe_pointer(p,sizeof(T));
    return ram_detail::load_unchecked<T>(p);
}
template <typename T>
inline void store(void *p,T v) {
    ram_observe_pointer(p,sizeof(T),true);
    ram_detail::store_unchecked(p,v);
}

namespace ram_detail {
template<class T>
inline void mirror_store(std::uint32_t at, const T &value) {
    before_ee_store(at, value, "store-slow");
    std::memcpy(g_ram + at, &value, sizeof value);
}
} // namespace ram_detail

inline std::uint8_t ld8(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return *p;
    return slow_ld8(a);
}

inline std::uint16_t ld16(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a,2)) return ram_detail::load_unchecked<std::uint16_t>(p);
    return slow_ld16(a);
}

inline std::uint32_t ld32(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a,4)) return ram_detail::load_unchecked<std::uint32_t>(p);
    return slow_ld32(a);
}

inline std::uint64_t ld64(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a,8)) return ram_detail::load_unchecked<std::uint64_t>(p);
    return slow_ld64(a);
}

inline void ld128(std::uint32_t a, Reg128 &out) {
    if (auto *p = fast<std::uint8_t>(a,16)) { std::memcpy(&out, p, 16); return; }
    slow_ld128(a, out);
}

inline void st8(std::uint32_t a, std::uint8_t v) {
    before_ee_store(a, v, "store");
    if (auto *p = ram_detail::fast_unchecked<std::uint8_t>(a)) { *p = v; return; }
    slow_st8(a, v);
}

inline void st16(std::uint32_t a, std::uint16_t v) {
    before_ee_store(a, v, "store");
    if (auto *p = ram_detail::fast_unchecked<std::uint8_t>(a)) { ram_detail::store_unchecked(p,v); return; }
    slow_st16(a, v);
}

inline void st32(std::uint32_t a, std::uint32_t v) {
    before_ee_store(a, v, "store");
    if (auto *p = ram_detail::fast_unchecked<std::uint8_t>(a)) { ram_detail::store_unchecked(p,v); return; }
    slow_st32(a, v);
}

inline void st64(std::uint32_t a, std::uint64_t v) {
    before_ee_store(a, v, "store");
    if (auto *p = ram_detail::fast_unchecked<std::uint8_t>(a)) { ram_detail::store_unchecked(p,v); return; }
    slow_st64(a, v);
}

inline void st128(std::uint32_t a, const Reg128 &v) {
    before_ee_store(a, v, "store");
    if (auto *p = ram_detail::fast_unchecked<std::uint8_t>(a)) { std::memcpy(p, &v, 16); return; }
    slow_st128(a, v);
}

// Consecutive LD/SD on a stable base, often a function's save area. Borrow
// only an unobserved, fully mapped span. On the scalar path a device access
// can change the next address or source, so read the registers in EE order.
template<unsigned... R>
inline void load_gprs64(Cpu &c, unsigned base, std::int32_t displacement) {
    constexpr auto bytes = sizeof...(R) * 8u;
    auto offset = static_cast<std::uint32_t>(displacement);
    const auto at = c.r[base].w[0] + offset;
    if (const auto span = ram_uncontended_span(at, bytes); span.size() == bytes) [[likely]] {
        const auto *p = span.data();
        ((c.r[R].d[0] = ram_detail::load_unchecked<std::uint64_t>(p), p += 8), ...);
    } else {
        ((c.r[R].d[0] = ld64(c.r[base].w[0] + offset), offset += 8), ...);
    }
}

template<unsigned... R>
inline void store_gprs64(Cpu &c, unsigned base, std::int32_t displacement) {
    constexpr auto bytes = sizeof...(R) * 8u;
    auto offset = static_cast<std::uint32_t>(displacement);
    const auto at = c.r[base].w[0] + offset;
    if (ram_policy::group_ram_writes(at, bytes)) [[likely]] {
        auto *p = g_ram + at;
        ((ram_detail::store_unchecked(p, c.r[R].d[0]), p += 8), ...);
    } else {
        ((st64(c.r[base].w[0] + offset, c.r[R].d[0]), offset += 8), ...);
    }
}

}

#include "ps2/unaligned.hpp"
