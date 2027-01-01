#pragma once
#include "ps2/gs_types.hpp"
#include <bit>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace ps2::gs {

// Packed host samples, not the storage footprint of a GS page. In particular
// the high lanes of a 32-bit page still travel as 4- or 8-bit indices.
constexpr unsigned bits_per_sample(unsigned format) noexcept {
    switch (format) {
    case PSMCT32: case PSMZ32: return 32;
    case PSMCT24: case PSMZ24: return 24;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
    default: return is_eight(format) ? 8u : is_four(format) ? 4u : 0u;
    }
}

// Texture sources admit color and indexed uploads only, never depth.
constexpr unsigned transfer_bits(unsigned format) noexcept {
    return format<PSMZ32 ? bits_per_sample(format) : 0u;
}
constexpr bool color_format(unsigned format) noexcept { return transfer_bits(format)>=16; }

// Zero denotes an unsupported format or an empty/out-of-range TRXREG.
// A packed nibble can continue into the next row; round only the final byte.
constexpr unsigned image_bytes(unsigned width,unsigned height,unsigned format) noexcept {
    if(width>4095 || height>4095)return 0;
    return (width*height*transfer_bits(format)+7u)/8u;
}

struct ClutExtent { unsigned width,height; };
constexpr ClutExtent csm1_extent(unsigned indexed) noexcept {
    return is_eight(indexed) ? ClutExtent{16,16} : is_four(indexed) ? ClutExtent{8,2} : ClutExtent{};
}

// Map logical CSM1 colors to packed sample offsets. An incomplete CLUT is
// representable only when the available colors form an unbroken prefix.
// A strip upload writes consecutive 8x2 tiles, two across each 16-wide row.
enum class ClutPacking { rectangle, strips };
inline std::vector<unsigned> csm1_indices(unsigned indexed,unsigned width,unsigned height,
                                          ClutPacking packing=ClutPacking::rectangle) {
    const auto count=palette_entries(indexed);
    if(!count || !width || !height || width>4095 || height>4095)
        throw std::runtime_error("Invalid CSM1 upload extent");
    std::vector<unsigned> entries;
    entries.reserve(count);
    for(unsigned k=0;k<count;++k) {
        const auto [x,y]=csm1_position(k,is_eight(indexed));
        unsigned offset;
        if(packing==ClutPacking::strips) {
            offset=((y/2)*2+x/8)*16+(y&1u)*8+(x&7u);
            if(offset>=width*height)continue;
        } else {
            if(x>=width || y>=height)continue;
            offset=y*width+x;
        }
        if(entries.size()!=k)throw std::runtime_error("Noncontiguous CSM1 palette");
        entries.push_back(offset);
    }
    return entries;
}

inline constexpr std::uint64_t tex0_image_mask=(0x3full<<20)|(15ull<<26)|(15ull<<30);
// Nonzero transfer dimensions; TEX0 stores ceiling log2, not the row stride.
constexpr std::uint64_t tex0_image(unsigned width,unsigned height,unsigned format) noexcept {
    return (std::uint64_t(format)<<20)|(std::uint64_t(std::bit_width(width-1u))<<26)|
           (std::uint64_t(std::bit_width(height-1u))<<30);
}

} // namespace ps2::gs
