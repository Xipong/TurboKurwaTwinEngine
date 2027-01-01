#pragma once
#include "ps2/gs_image_transfer.hpp"
#include <array>
#include <cstdint>
#include <stdexcept>

namespace ps2::tim2 {

struct Level {
    unsigned offset{},width{},height{},bytes{};
};
struct Picture {
    unsigned offset{},format{},levels{};
    std::array<Level,7> images{};
    unsigned palette_offset{},palette_bytes{},colors{},palette_format{};
    gs::ClutPacking packing{};

    std::vector<unsigned> palette_indices() const {
        return gs::csm1_indices(format,16,colors/16,packing);
    }
};

// Read little-endian scalar fields at file-relative offsets. A deferred RAM
// source must not resolve the pixel body while preparing the descriptor.
// The result contains no borrowed storage. All offsets are file-relative.
template<class Read>
Picture picture(unsigned extent,unsigned selected,Read read) {
    const auto u8=[&](unsigned at){return read.template operator()<std::uint8_t>(at);};
    const auto u16=[&](unsigned at){return read.template operator()<std::uint16_t>(at);};
    const auto u32=[&](unsigned at){return read.template operator()<std::uint32_t>(at);};
    if(extent<16 || u32(0)!=0x324d4954)throw std::runtime_error("Invalid TIM2 file header");
    const auto version=u8(4),alignment=u8(5);
    if((version!=3 && version!=4) || alignment>1 || selected>=u16(6))
        throw std::runtime_error("Invalid TIM2 file header or picture selector");
    unsigned at=alignment ? 128u : 16u,size{};
    for(unsigned i=0;;++i) {
        if(at>extent || extent-at<48)throw std::runtime_error("Truncated TIM2 picture header");
        size=u32(at);
        if(size<48 || size>extent-at)throw std::runtime_error("Invalid TIM2 picture extent");
        if(i==selected)break;
        at+=size;
    }
    Picture result;
    result.offset=at;
    const unsigned header=u16(at+12),type=u8(at+19),levels=u8(at+17);
    const unsigned image_size=u32(at+8),palette_size=u32(at+4);
    if(header<48 || type<1 || type>5 || !levels || levels>result.images.size() ||
       std::uint64_t(header)+image_size+palette_size>size ||
       (levels>1 && header<64u+4u*(levels-1)))throw std::runtime_error("Invalid TIM2 picture layout");
    constexpr unsigned formats[]{gs::PSMCT16,gs::PSMCT24,gs::PSMCT32,gs::PSMT4,gs::PSMT8};
    result.format=formats[type-1];
    result.levels=levels;
    unsigned width=u16(at+20),height=u16(at+22),offset=0;
    for(unsigned i=0;i<levels;++i) {
        if(i) {
            const auto step=u32(at+64+4*(i-1));
            if(step>image_size-offset)throw std::runtime_error("Invalid TIM2 mip offset");
            offset+=step;
            width/=2;height/=2;
        }
        const auto bytes=gs::image_bytes(width,height,result.format);
        if(!bytes || bytes>image_size-offset)throw std::runtime_error("Invalid TIM2 mip extent");
        result.images[i]={at+header+offset,width,height,bytes};
    }
    const auto clut=u8(at+18);
    if(!clut)return result;
    const unsigned colors=u16(at+14),color_type=clut&63u,flags=clut&0xc0u;
    if(!gs::is_indexed(result.format) || !colors || colors>512 || (colors&15u) ||
       !color_type || color_type>3 || flags==0xc0 || (flags==0x40 && type!=4))
        throw std::runtime_error("Unsupported TIM2 palette layout");
    result.palette_format=formats[color_type-1];
    if(gs::image_bytes(colors,1,result.palette_format)>palette_size)
        throw std::runtime_error("Truncated TIM2 palette");
    result.colors=colors;
    result.palette_offset=at+header+image_size;
    result.palette_bytes=palette_size;
    result.packing=(flags==0x40 || (!flags && type==5)) ? gs::ClutPacking::rectangle : gs::ClutPacking::strips;
    return result;
}

} // namespace ps2::tim2
