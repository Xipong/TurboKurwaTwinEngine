#pragma once

// Include after the RAM mapping. Read barriers observe exactly the bytes
// requested. A scalar store skips the read barrier for its destination.
#include "ram_layout.hpp"

namespace ps2 {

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

}

#include "ps2/unaligned.hpp"
