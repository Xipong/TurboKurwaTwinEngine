#pragma once
#include <at1/material_pipeline.hpp>
#include <array>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <vector>

namespace ps2::renderer::gpu {

// One owner serializes recording and submission. A command list can retain
// the underlying GPU resources without keeping the CPU payload alive. Its
// recorded readers must survive until admission and then fence completion.
template<class T,std::size_t Capacity> class CompletedResourcePool {
    using Lease=std::shared_ptr<T>;
    struct Slot {
        Lease payload;
        At1VkSubmissionIndex last_submit{};
        bool recorded{};
        bool reusable(At1VkSubmissionIndex completed) const {
            return payload.use_count()==1 && !recorded && last_submit<=completed;
        }
    };
    std::array<Slot,Capacity> slots_{};
public:
    template<class Fits> Lease acquire(At1VkSubmissionIndex completed,Fits fits) const {
        for(const auto &slot:slots_)
            if(slot.reusable(completed) && fits(*slot.payload))return slot.payload;
        return {};
    }

    // Admit newly allocated storage, preferring vacancies to eviction. A
    // burst beyond the budget stays with its caller, not in the pool.
    bool remember(const Lease &payload,At1VkSubmissionIndex completed) {
        if(!payload)return false;
        Slot *vacant=nullptr,*idle=nullptr;
        for(auto &slot:slots_) {
            if(slot.payload==payload)return true;
            if(!slot.payload && !vacant)vacant=&slot;
            if(!idle && slot.reusable(completed))idle=&slot;
        }
        auto *slot=vacant ? vacant : idle;
        if(!slot)return false;
        *slot={payload};
        return true;
    }

    // Only tests CPU ownership and unsubmitted readers, not GPU completion.
    // Accept const and mutable leases without a converting shared_ptr copy.
    template<class U> bool exclusive(const std::shared_ptr<U> &payload) const {
        for(const auto &slot:slots_)if(slot.payload.get()==payload.get())
            return !slot.recorded && payload.use_count()==2;
        return payload.use_count()==1;
    }
    void record(const T *payload) {
        if(!payload)return;
        for(auto &slot:slots_)if(slot.payload.get()==payload) {slot.recorded=true;return;}
    }
    void submitted(At1VkSubmissionIndex fence) {
        if(!fence)return;
        for(auto &slot:slots_)if(slot.recorded) {
            slot.last_submit=fence;
            slot.recorded=false;
        }
    }
    void clear() { slots_={}; }
};

inline bool plane_fits(At1VkTexture texture,unsigned w,unsigned h,At1VkTextureFormat format) {
    return texture && at1VkTextureGetWidth(texture)==w && at1VkTextureGetHeight(texture)==h &&
           at1VkTextureGetFormat(texture)==format;
}

// Returns one owned reference. Only the scene pipeline's color format can
// use ordered local reads; these sampled attachments do not require storage.
[[nodiscard]] inline At1VkTexture create_scene_attachment(At1VkDevice device,unsigned w,unsigned h,At1VkTextureFormat format) {
    using Pipeline=::at1::vulkan_scene::MaterialPipeline;
    At1VkTextureDescriptor desc{};
    desc.size={w,h,1};
    desc.format=format;
    desc.usage=At1VkTextureUsage_TransferSrc|At1VkTextureUsage_TransferDst|At1VkTextureUsage_Sampled|
        (format==Pipeline::depth_format ? At1VkTextureUsage_DepthStencilAttachment : At1VkTextureUsage_ColorAttachment);
    if(format==Pipeline::color_format && at1VkDeviceHasFeature(device,At1VkFeatureName_OrderedColorAttachmentRead))
        desc.usage|=At1VkTextureUsage_InputAttachment;
    auto texture=at1VkDeviceCreateTexture(device,&desc);
    if(!texture)throw std::runtime_error("allocate scene attachment");
    return texture;
}

// CPU seals protect every not-yet-submitted reader. Subsequent writes use
// the same ordered queue, so reuse does not require waiting for a fence.
// Only the factory above populates this pool: device and format determine
// usage. Clear on device teardown or when dropping the retained high-water mark.
using SealedImage=std::shared_ptr<At1VkTextureImpl>;
class OrderedAttachmentPool {
    struct Entry { At1VkDevice device; SealedImage image; };
    std::vector<Entry> images_;
    friend SealedImage acquire_image(OrderedAttachmentPool &,At1VkDevice,unsigned,unsigned,At1VkTextureFormat);
public:
    void clear() { images_.clear(); }
};

inline SealedImage acquire_image(OrderedAttachmentPool &pool,At1VkDevice device,unsigned w,unsigned h,At1VkTextureFormat format) {
    for(const auto &entry:pool.images_)
        if(entry.device==device && entry.image.use_count()==1 && plane_fits(entry.image.get(),w,h,format))
            return entry.image;
    SealedImage image(create_scene_attachment(device,w,h,format),at1VkTextureRelease);
    pool.images_.push_back({device,image});
    return image;
}

} // namespace ps2::renderer::gpu
