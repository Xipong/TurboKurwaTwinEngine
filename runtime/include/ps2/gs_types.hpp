#pragma once

#include <cstdint>

namespace ps2::gs {

inline constexpr std::uint32_t kMemorySize = 4u << 20;
inline constexpr std::uint32_t kPageBytes = 8192;

enum Psm : std::uint32_t {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

constexpr bool is_four(unsigned psm) noexcept {
    return psm==PSMT4 || psm==PSMT4HL || psm==PSMT4HH;
}
constexpr bool is_eight(unsigned psm) noexcept {
    return psm==PSMT8 || psm==PSMT8H;
}
constexpr bool is_indexed(unsigned psm) noexcept {
    return is_four(psm) || is_eight(psm);
}
constexpr unsigned palette_entries(unsigned psm) noexcept {
    return is_four(psm) ? 16u : is_eight(psm) ? 256u : 0u;
}

// CSM1 exchanges bits 3 and 4 in either direction for the 256-color
// layout. A 16-color bank is two rows of eight. CSM2 addresses a line.
constexpr unsigned index8_position(unsigned i) noexcept {
    return (i&~24u)|((i&8u)<<1)|((i&16u)>>1);
}
struct ClutPosition { unsigned x,y; };
// The 1 KiB CSM1 latch holds 32 banks of 16-bit colors or 16 banks of
// 32-bit colors. With a shifted 32-bit I8 palette, only the suffix loads
// and reads beyond it repeat the final bank. CSM2 retains its linear layout.
struct ClutRange { unsigned first,count; };
constexpr ClutRange clut_range(std::uint64_t tex0) noexcept {
    const auto entries=palette_entries(unsigned(tex0>>20)&63u);
    if(!entries)return {};
    const auto cpsm=unsigned(tex0>>51)&15u,csa=unsigned(tex0>>56)&31u;
    const bool linear=(tex0>>55)&1u;
    if(linear || cpsm==PSMCT16 || cpsm==PSMCT16S)return {csa*16,entries};
    const unsigned first=(csa&15u)*16;
    return {first,entries==256 ? 256-first : entries};
}
constexpr ClutPosition csm1_position(unsigned i,bool eight) noexcept {
    if(!eight)return {i&7u,i>>3};
    const unsigned slot=index8_position(i);
    return {slot&15u,slot>>4};
}

struct Vertex {
    std::uint32_t x, y, z;
    std::uint8_t r, g, b, a;
    float q, s, t;
    std::uint32_t u, v;
    std::uint8_t f;
};

} // namespace ps2::gs
