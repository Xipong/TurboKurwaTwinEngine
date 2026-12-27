#pragma once

#include <at1/vulkan.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace at1::texture_sampling {

inline At1VkSampler create_sampler(At1VkDevice device,unsigned repeat_axes,bool linear,
                                  std::uint16_t mip_anisotropy=0) {
    auto desc=AT1_VK_SAMPLER_DESCRIPTOR_INIT;
    if(repeat_axes&1u)desc.addressModeU=At1VkAddressMode_Repeat;
    if(repeat_axes&2u)desc.addressModeV=At1VkAddressMode_Repeat;
    if(linear || mip_anisotropy)desc.minFilter=desc.magFilter=At1VkFilterMode_Linear;
    if(mip_anisotropy) {
        desc.mipmapFilter=At1VkMipmapFilterMode_Linear;
        if(mip_anisotropy>1 && at1VkDeviceHasFeature(device,At1VkFeatureName_SamplerAnisotropy)) {
            desc.maxAnisotropy=mip_anisotropy;
            if(auto sampler=at1VkDeviceCreateSampler(device,&desc))return sampler;
            desc.maxAnisotropy=1;
        }
    }
    return at1VkDeviceCreateSampler(device,&desc);
}

inline unsigned full_levels(unsigned width,unsigned height) {
    return std::bit_width(std::max(width,height));
}

// Integer box filtering in UNORM byte space. Partition each source dimension
// across the destination so odd right and bottom edges contribute exactly once.
inline std::vector<std::uint32_t> downsample(std::span<const std::uint32_t> prior,
                                             unsigned width,unsigned height) {
    if(!width || !height || std::uint64_t(width)*height!=prior.size())return {};
    const auto w=std::max(1u,width/2),h=std::max(1u,height/2);
    std::vector<std::uint32_t> result(std::size_t(w)*h);
    // Only the last column or row can have a footprint other than 2x2.
    const auto pairs=w-(width&1u), rows=h-(height&1u);
    for(unsigned y=0;y<h;++y) {
        const auto *top=prior.data()+std::size_t(2*y)*width;
        const auto *bottom=top+width;
        auto *out=result.data()+std::size_t(y)*w;
        const auto regular=y<rows ? pairs : 0u;
        for(unsigned x=0;x<regular;++x) {
            // Sum two channels at once. Each 16-bit lane fits 4*255+2,
            // including the bias for one rounding step after all four taps.
            constexpr std::uint32_t pair=0x00ff00ffu;
            const auto a=top[2*x],b=top[2*x+1],c=bottom[2*x],d=bottom[2*x+1];
            const auto rb=(a&pair)+(b&pair)+(c&pair)+(d&pair)+0x00020002u;
            const auto ga=((a>>8)&pair)+((b>>8)&pair)+((c>>8)&pair)+((d>>8)&pair)+0x00020002u;
            out[x]=((rb>>2)&pair) | (((ga>>2)&pair)<<8);
        }
        for(unsigned x=regular;x<w;++x) {
            unsigned sums[4]{},count=0;
            const auto end_y=y+1==h ? height : 2*(y+1);
            const auto end_x=x+1==w ? width : 2*(x+1);
            for(unsigned j=2*y;j<end_y;++j)
                for(unsigned i=2*x;i<end_x;++i) {
                    const auto pixel=prior[std::size_t(j)*width+i];
                    for(unsigned channel=0;channel<4;++channel)sums[channel]+=(pixel>>(channel*8))&255u;
                    ++count;
                }
            for(unsigned channel=0;channel<4;++channel)
                out[x]|=((sums[channel]+count/2)/count)<<(channel*8);
        }
    }
    return result;
}

// All images are RGBA8 here. Authored levels can be separate immutable
// planes, a packed chain, or one original plane with a generated suffix.
class RgbaMips {
    std::array<At1VkRgba8MipData,32> planes_{};
    unsigned width_,height_,count_{};
    std::size_t words_{};

public:
    RgbaMips(unsigned width,unsigned height,unsigned levels) : width_(width),height_(height) {
        if(!width || !height || !levels || levels>full_levels(width,height))return;
        for(unsigned i=0;i<levels;++i) {
            const auto count=std::uint64_t(std::max(1u,width>>i))*std::max(1u,height>>i);
            if(count>SIZE_MAX/4-words_)return;
            planes_[i].wordCount=static_cast<std::size_t>(count);
            words_+=planes_[i].wordCount;
        }
        count_=levels;
    }

    std::size_t bytes() const {return count_ ? 4*words_ : 0;}

    bool bind(unsigned level,std::span<const std::uint32_t> pixels) {
        if(level>=count_ || pixels.size()!=planes_[level].wordCount)return false;
        planes_[level].pixels=pixels.data();
        return true;
    }

    // Retain CPU rows through an interrupted Vulkan admission. The caller
    // releases this storage once all levels have a single upload receipt.
    bool generate(std::span<const std::uint32_t> base,
                  std::vector<std::vector<std::uint32_t>> &lower) {
        if(!bind(0,base))return false;
        lower.resize(count_-1);
        auto width=width_,height=height_;
        for(unsigned i=1;i<count_;++i) {
            auto &pixels=lower[i-1];
            if(pixels.empty())pixels=downsample(base,width,height);
            if(!bind(i,pixels))return false;
            base=pixels;
            width=std::max(1u,width/2);
            height=std::max(1u,height/2);
        }
        return true;
    }

    bool upload(At1VkDevice device,At1VkTexture texture) const {
        for(unsigned i=0;i<count_;++i)if(!planes_[i].pixels)return false;
        return count_ && at1VkUploadRgba8MipChain(device,texture,count_,planes_.data());
    }

    // Promote a flushed immutable RGBA8 buffer into an unpublished image.
    // The caller's upload capture owns the base copy and all lower levels.
    // Existing RGB commands retain the original buffer until they retire.
    bool upload_from_buffer(At1VkDevice device,At1VkTexture texture,At1VkBuffer base) const {
        if(!count_ || !device || !texture || !base ||
           at1VkTextureGetFormat(texture)!=At1VkTextureFormat_RGBA8Unorm ||
           at1VkTextureGetWidth(texture)!=width_ || at1VkTextureGetHeight(texture)!=height_ ||
           at1VkTextureGetMipLevelCount(texture)!=count_ ||
           at1VkBufferGetSize(base)!=planes_[0].wordCount*sizeof(std::uint32_t))return false;
        std::vector<std::vector<std::uint32_t>> lower;
        if(count_>1) {
            const auto *words=static_cast<const std::uint32_t *>(at1VkBufferHostPointer(base));
            auto chain=*this;
            if(!words || !chain.generate({words,planes_[0].wordCount},lower))return false;
        }
        auto to=AT1_VK_TEXEL_COPY_TEXTURE_INFO_INIT;
        to.texture=texture;
        const auto layout=AT1_VK_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        At1VkExtent3D extent{width_,height_,1};
        if(!at1VkUploadTextureFromBuffer(device,&to,base,&layout,&extent))return false;
        for(const auto &pixels:lower) {
            ++to.mipLevel;
            extent.width=std::max(1u,extent.width/2);
            extent.height=std::max(1u,extent.height/2);
            if(!at1VkUploadTexture(device,&to,pixels.data(),pixels.size()*sizeof(std::uint32_t),
                                    &layout,&extent))return false;
        }
        return true;
    }

    bool upload_packed(At1VkDevice device,At1VkTexture texture,std::span<const std::byte> rgba) const {
        if(!count_ || rgba.size()!=bytes())return false;
        // Byte views into an asset need not be word-aligned.
        std::vector<std::uint32_t> aligned;
        auto data=rgba.data();
        if(reinterpret_cast<std::uintptr_t>(data)%alignof(std::uint32_t)) {
            aligned.resize(words_);
            std::memcpy(aligned.data(),data,rgba.size());
            data=reinterpret_cast<const std::byte *>(aligned.data());
        }
        auto packed=*this;
        for(unsigned i=0;i<count_;++i) {
            packed.planes_[i].pixels=reinterpret_cast<const std::uint32_t *>(data);
            data+=4*planes_[i].wordCount;
        }
        return packed.upload(device,texture);
    }
};

} // namespace at1::texture_sampling
