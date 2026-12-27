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
    for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x) {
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
            result[std::size_t(y)*w+x]|=((sums[channel]+count/2)/count)<<(channel*8);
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
