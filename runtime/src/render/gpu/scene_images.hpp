#pragma once
#include <at1/vulkan_upload_stream.hpp>
#include <memory>
#include <array>
#include <algorithm>
#include <map>
#include <span>
#include <type_traits>
#include <stdexcept>
#include <utility>
#include <cstdint>

namespace ps2::renderer::gpu::hw {

// Completed checkpoint bytes, owned by the exact color generation or shared
// depth allocation. The storage may be mapped readback memory. These leases
// never retain the source texture or acquire permission to write it.
struct SceneCheckpointPlane {
    std::shared_ptr<const void> storage;
    std::span<const std::uint32_t> pixels;
    explicit operator bool() const noexcept {return storage && !pixels.empty();}
};

// Storage is a property of the render pass, not of a game chart. Display
// colors may be re-imported; offscreen storage need not accept transfers.
inline At1VkTextureDescriptor scene_color_descriptor(unsigned w,unsigned h,bool display,bool local) {
    At1VkTextureDescriptor td = At1VkTextureDescriptor{};
    td.size = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), 1};
    td.mipLevelCount = 1;
    td.format = At1VkTextureFormat_RGBA8Unorm;
    td.trackDisplayPaint=display;
    td.usage = At1VkTextureUsage_ColorAttachment | At1VkTextureUsage_Storage | At1VkTextureUsage_Sampled | At1VkTextureUsage_TransferSrc;
    if (local) td.usage |= At1VkTextureUsage_InputAttachment;
    if (display) td.usage |= At1VkTextureUsage_TransferDst;
    return td;
}
inline At1VkTexture scene_color(At1VkDevice device,unsigned w,unsigned h,bool display,bool local) {
    const auto desc=scene_color_descriptor(w,h,display,local);
    return at1VkDeviceCreateTexture(device,&desc);
}

inline At1VkTexture scene_raster_depth(At1VkDevice device,unsigned width,unsigned height) {
    At1VkTextureDescriptor td = At1VkTextureDescriptor{};
    td.size = {width,height,1};
    td.mipLevelCount = 1;
    td.format = At1VkTextureFormat_D32Float;
    // Retained native seeds can restore this canonical D32 plane directly.
    td.usage = At1VkTextureUsage_DepthStencilAttachment | At1VkTextureUsage_Sampled |
        At1VkTextureUsage_TransferSrc | At1VkTextureUsage_TransferDst;
    return at1VkDeviceCreateTexture(device,&td);
}

// Sample-only fallback depth is raw, not a D32 attachment. A capture band
// is rendered directly; a retained image receives a storage write instead.
inline At1VkTexture sampled_rgba(At1VkDevice device,unsigned width,unsigned height,
                                At1VkTextureUsage writer,At1VkText label={}) {
    At1VkTextureDescriptor desc{};
    desc.size={width,height,1};desc.format=At1VkTextureFormat_RGBA8Unorm;
    desc.mipLevelCount=1;desc.label=label;
    desc.usage=At1VkTextureUsage_Sampled|writer;
    return at1VkDeviceCreateTexture(device,&desc);
}
inline bool scene_fallback_images(At1VkDevice device,At1VkTexture &color,At1VkTexture &depth) {
    color=sampled_rgba(device,1,1,At1VkTextureUsage_Storage);
    At1VkTextureDescriptor desc{};
    desc.size={1,1,1};desc.mipLevelCount=1;
    desc.format=At1VkTextureFormat_R32Uint;desc.usage=At1VkTextureUsage_Sampled;
    depth=at1VkDeviceCreateTexture(device,&desc);
    return color && depth;
}

inline At1VkTexture allocate_feedback(At1VkDevice device,unsigned width,unsigned height,At1VkTextureFormat format,bool snapshot) {
    auto desc=At1VkTextureDescriptor{};
    desc.size={width,height,1};
    desc.format=format;
    desc.usage=At1VkTextureUsage_Sampled|At1VkTextureUsage_TransferDst;
    desc.sceneSnapshot=snapshot;
    return at1VkDeviceCreateTexture(device,&desc);
}

inline At1VkTexture feedback_image(At1VkDevice device,unsigned width,unsigned height,At1VkTextureFormat format,bool snapshot=true) {
    const auto image=allocate_feedback(device,width,height,format,snapshot);
    if (!image)throw std::runtime_error("Cannot allocate sampled feedback image");
    return image;
}

// A replay may be the first recording to touch these images. Retain the
// initialization receipt so abandoning that recording cannot orphan layout work.
template<class Device,class Plane>
struct ReplayImages {
    std::uint32_t width{},height{};
    Plane color,depth,frozen,raster;
    std::unique_ptr<::at1::vulkan::UploadStream> initializer;
    template<class Allocate>
    At1VkTexture admit(At1VkEncoder encoder,Plane &plane,Allocate allocate) {
        if(!plane.texture) {
            if(!initializer)initializer=std::make_unique<::at1::vulkan::UploadStream>(Device::device());
            auto capture=initializer->capture();
            using Texture=std::unique_ptr<std::remove_pointer_t<At1VkTexture>,decltype(&at1VkTextureRelease)>;
            Texture texture(allocate(),at1VkTextureRelease);
            if(!texture)throw std::runtime_error("Cannot allocate replay feedback image");
            auto receipt=capture.seal();
            plane.initialization=std::move(receipt);
            plane.texture=texture.release();
        }
        plane.initialization.use(encoder);
        return plane.texture;
    }
    At1VkTexture raster_input(At1VkEncoder encoder) {
        return admit(encoder,raster,[&] {
            auto d=At1VkTextureDescriptor{};
            d.size={width,height,1};d.format=At1VkTextureFormat_R32Uint;
            d.usage=At1VkTextureUsage_ColorAttachment|At1VkTextureUsage_InputAttachment|At1VkTextureUsage_Storage;
            return at1VkDeviceCreateTexture(Device::device(),&d);
        });
    }
    At1VkTexture image(At1VkEncoder encoder,Plane &plane,At1VkTextureFormat format,bool snapshot=true) {
        return admit(encoder,plane,[&] {return feedback_image(Device::device(),width,height,format,snapshot);});
    }
};

// Only handed-off generations enter this pool. A name match is not a
// lease: the caller must also prove that no sampled alias is still live.
template<class Generation,std::size_t Capacity>
class SpareBackings {
    static_assert(Capacity>0);
    using Owner=std::unique_ptr<Generation>;
    std::array<Owner,Capacity> slots_{};
public:
    void visit(auto fn) {for(auto &slot:slots_)if(slot)fn(*slot);}
    Owner take(auto matches) {
        for(auto &slot:slots_)if(slot && matches(*slot))return std::move(slot);
        return {};
    }
    void offer(Owner &entry,std::uint64_t budget,auto cost) {
        const auto bytes=cost(*entry);
        if(bytes>budget)return;
        std::uint64_t used=0;
        visit([&](const auto &g){used+=cost(g);});
        auto slot=std::ranges::find_if(slots_,[](const auto &s){return !s;});
        while(slot==slots_.end() || used>budget-bytes) {
            slot=std::ranges::min_element(slots_,[](const auto &a,const auto &b){
                return a && (!b || a->id<b->id);
            });
            used-=cost(**slot);
            slot->reset();
        }
        *slot=std::move(entry);
    }
};

// A frozen source is exclusively leased. A shadow may be reused at the
// same extent in command order, but cannot be evicted during its recording.
// Both count against the same budget, including checked-out sources. Plane
// owns its image and returns its bytes on reset/destruction.
template<class Plane,std::size_t N>
class FeedbackCache {
    using Extent=std::pair<unsigned,unsigned>;
    struct Slot {int width{},height{}; Plane storage;};
    std::array<Slot,N> idle_{};
    std::map<Extent,Plane> shadows_;
    Extent recent_{};
    Plane *last_{};
    std::uint64_t recording_{1};
public:
    void next_recording() {++recording_;}
    void clear() {
        last_=nullptr;
        shadows_.clear();
        for(auto &slot:idle_)slot.storage.reset();
    }
    bool retain(int w,int h,At1VkTexture &image,std::uint64_t &size) {
        for(auto &slot:idle_)if(!slot.storage.texture) {
            slot.width=w;slot.height=h;
            slot.storage.texture=std::exchange(image,nullptr);
            slot.storage.bytes=std::exchange(size,0);
            return true;
        }
        return false;
    }
    bool reuse(int w,int h,At1VkTexture &image,std::uint64_t &size) {
        for(auto &slot:idle_)if(slot.storage.texture && slot.width==w && slot.height==h) {
            image=std::exchange(slot.storage.texture,nullptr);
            size=std::exchange(slot.storage.bytes,0);
            return true;
        }
        return false;
    }
    const Plane *image(At1VkDevice device,Extent extent,Extent drawable,bool acquire,
                       std::uint64_t &used,std::uint64_t limit,const char **failure) try {
        auto *result=extent==recent_ ? last_ : nullptr;
        if(!result) {
            if(auto found=shadows_.find(extent);found!=shadows_.end())result=&found->second;
            else if(!acquire)return nullptr;
            else {
                const auto bytes=std::uint64_t(extent.first)*extent.second*4;
                const auto full=[&]{return used>limit || bytes>limit-used;};
                if(full()) {
                    for(auto &slot:idle_)slot.storage.reset();
                    for(auto it=shadows_.begin();it!=shadows_.end();) {
                        if(it->first==drawable || it->second.recording==recording_) {++it;continue;}
                        if(last_==&it->second)last_=nullptr;
                        it=shadows_.erase(it);
                    }
                    if(full()) {
                        if(failure)*failure="scene snapshot memory budget";
                        return nullptr;
                    }
                }
                std::unique_ptr<At1VkTextureImpl,decltype(&at1VkTextureRelease)> texture(
                    allocate_feedback(device,extent.first,extent.second,At1VkTextureFormat_RGBA8Unorm,true),
                    at1VkTextureRelease);
                if(!texture) {
                    if(failure)*failure="scene snapshot allocation";
                    return nullptr;
                }
                result=&shadows_.try_emplace(extent).first->second;
                result->texture=texture.release();
                result->bytes=bytes;
                used+=bytes;
            }
            recent_=extent;last_=result;
        }
        if(acquire)result->recording=recording_;
        return result;
    } catch(const std::bad_alloc &) {
        if(failure)*failure="scene snapshot allocation";
        return nullptr;
    }
};

} // namespace ps2::renderer::gpu::hw
