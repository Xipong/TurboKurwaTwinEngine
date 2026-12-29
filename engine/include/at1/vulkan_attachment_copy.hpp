#pragma once

#include <at1/vulkan.h>
#include <array>
#include <cstddef>
#include <stdexcept>
#include <utility>

namespace at1::vulkan_scene {

// One snapshot dependency for independent attachment pairs at the same
// boundary. Skip absent pairs without changing order. The native encoder
// resolves the single aspect of each color, integer or D32 attachment.
template<class Pair,std::size_t N>
void copy_attachments(At1VkEncoder encoder,At1VkImageSize extent,const std::array<Pair,N> &planes,
                      At1VkImageOffset source={},At1VkImageOffset destination={}) {
    static_assert(N>=1 && N<=3);
    At1VkImageSlice from[N]{},to[N]{};
    unsigned count=0;
    for(const auto &[src,dst]:planes) {
        if(!src && !dst)continue;
        if(!src || !dst)throw std::logic_error("Incomplete scene attachment copy");
        from[count].texture=src;from[count].origin=source;
        to[count].texture=dst;to[count].origin=destination;
        ++count;
    }
    if(!count)throw std::logic_error("Empty scene attachment copy");
    if constexpr(N==3)if(count==3)return at1VkEncoderCopyTextureTriple(encoder,from,to,&extent);
    if constexpr(N>=2)if(count==2)return at1VkEncoderCopyTexturePair(encoder,from,to,&extent);
    at1VkEncoderCopyTextureToTexture(encoder,from,to,&extent);
}

} // namespace at1::vulkan_scene
