#pragma once

#include "surface_programs.hpp"
#include "ps2/video_geometry.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>

namespace ps2::renderer::gpu {

inline At1VkBuffer surface_buffer(At1VkDevice device,std::uint64_t bytes,At1VkBufferUsage usage) {
    auto desc=AT1_VK_BUFFER_DESCRIPTOR_INIT;
    desc.size=bytes;
    desc.usage=usage|At1VkBufferUsage_CopyDst;
    return at1VkDeviceCreateBuffer(device,&desc);
}

inline At1VkDescriptorSet surface_group(At1VkDevice device,At1VkDescriptorSetLayout layout,
                                        std::initializer_list<At1VkDescriptorSetEntry> entries) {
    auto desc=AT1_VK_DESCRIPTOR_SET_DESCRIPTOR_INIT;
    desc.layout=layout;
    desc.entries=entries.begin();
    desc.entryCount=entries.size();
    return at1VkDeviceCreateDescriptorSet(device,&desc);
}

inline At1VkDescriptorSet blit_group(At1VkDevice device,At1VkDescriptorSetLayout layout,At1VkSampler sampler,
                                     At1VkBuffer params,At1VkTexture texture) {
    if (!texture) return nullptr;
    return surface_group(device,layout,{
        {0,nullptr,0,AT1_VK_WHOLE_SIZE,sampler,nullptr},
        {1,params,0,sizeof(native_video::BlitUniform),nullptr,nullptr},
        {2,nullptr,0,AT1_VK_WHOLE_SIZE,nullptr,texture}});
}

// A rejected upload must not cache unwritten parameters. Optional host
// accounting may wrap the upload, but commit follows a successful write.
class BlitUniformCache {
    std::optional<native_video::BlitParams> written_;
public:
    void reset() { written_.reset(); }
    bool valid() const { return written_.has_value(); }
    void write(const native_video::BlitParams &params,auto &&upload) {
        if (written_==params) return;
        upload(native_video::blit_uniform(params));
        written_=params;
    }
};

struct SurfacePaint {
    native_video::RepaintRegion crop{};
    native_video::PixelRect area{};
    bool overwrite{};
};

// Damage bounds cover everything the next paint changes, including pixels
// that became black. A restricted scene draw alone cannot preserve letterboxes.
constexpr SurfacePaint plan_surface_paint(native_video::SceneExtent drawable,native_video::PixelRect viewport,
        native_video::RepaintRegion crop={},std::optional<native_video::PixelRect> damage={},bool retained_bars=false) {
    using native_video::RepaintRegion;
    if (damage) {
        if (crop.bounded()) {
            const auto &a=crop.rect;
            const auto &b=*damage;
            const auto x=std::max(a.x,b.x),y=std::max(a.y,b.y);
            const auto right=std::min(a.x+a.width,b.x+b.width),bottom=std::min(a.y+a.height,b.y+b.height);
            crop=RepaintRegion::clipped({x,y,right>x ? right-x : 0,bottom>y ? bottom-y : 0});
        } else crop=RepaintRegion::clipped(*damage);
        return {crop,*damage,crop.rect==*damage};
    }
    const bool full=viewport.width==drawable.width && viewport.height==drawable.height;
    const bool keep_bars=!crop.bounded() && !full && retained_bars;
    return {crop,keep_bars ? viewport : native_video::PixelRect{},!crop.bounded() && (full || keep_bars)};
}

inline void bind_surface_layer(At1VkRenderPass pass,At1VkRenderPipeline pipeline,
                               At1VkDescriptorSet group,native_video::PixelRect rect) {
    at1VkRenderPassSetViewport(pass,float(rect.x),float(rect.y),float(rect.width),float(rect.height),0.f,1.f);
    at1VkRenderPassSetPipeline(pass,pipeline);
    at1VkRenderPassSetDescriptorSet(pass,0,group,0,nullptr);
}

// Leave the pass open for authored UI and optional overlays. When the source
// is absent (an overlay-only redraw), always establish an opaque black base.
inline At1VkRenderPass begin_surface_paint(At1VkEncoder encoder,At1VkTexture texture,
        native_video::SceneExtent extent,native_video::PixelRect viewport,const native_video::BlitParams &params,
        const SurfacePrograms &programs,At1VkDescriptorSet picture,const SurfacePaint &paint) {
    auto color=AT1_VK_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view=texture;
    color.loadOp=picture && paint.overwrite ? At1VkLoadOp_Undefined : At1VkLoadOp_Clear;
    color.storeOp=At1VkStoreOp_Store;
    color.clearValue={0.,0.,0.,1.};
    auto desc=AT1_VK_RENDER_PASS_DESCRIPTOR_INIT;
    desc.colorAttachmentCount=1;
    desc.colorAttachments=&color;
    if (picture && !paint.area.empty()) std::ranges::copy(paint.area.array(),desc.renderArea);
    const auto pass=at1VkEncoderBeginRenderPass(encoder,&desc);
    if (!pass) throw std::runtime_error("cannot begin native presentation pass");
    if (picture) {
        bind_surface_layer(pass,programs.select(params,extent.width,extent.height),picture,viewport);
        if (!paint.crop.bounded()) {
            at1VkRenderPassDraw(pass,3,1,0,0);
        } else if (paint.crop.draws()) {
            const auto &[x,y,w,h]=paint.crop.rect;
            at1VkRenderPassSetScissorRect(pass,x,y,w,h);
            at1VkRenderPassDraw(pass,3,1,0,0);
            at1VkRenderPassSetScissorRect(pass,0,0,extent.width,extent.height);
        }
    }
    return pass;
}

struct SurfaceOverlay {
    At1VkDescriptorSetLayout layout{};
    At1VkDescriptorSet group{};
    At1VkBuffer pixels{},rect{};
    std::uint64_t capacity{};
    std::uint32_t x{},y{},width{},height{};
    bool on{};

    SurfaceOverlay()=default;
    SurfaceOverlay(const SurfaceOverlay &)=delete;
    ~SurfaceOverlay() { reset(); }
    void reset() {
        if (group) at1VkDescriptorSetRelease(std::exchange(group,nullptr));
        if (layout) at1VkDescriptorSetLayoutRelease(std::exchange(layout,nullptr));
        if (pixels) at1VkBufferRelease(std::exchange(pixels,nullptr));
        if (rect) at1VkBufferRelease(std::exchange(rect,nullptr));
        capacity=0;
        on=false;
    }
    bool initialize(At1VkDevice device) {
        if (!layout) layout=create_overlay_layout(device);
        if (!rect) rect=surface_buffer(device,sizeof(At1VkRect2D),At1VkBufferUsage_Uniform);
        return layout && rect;
    }

    static std::uint64_t limit(const At1VkLimits &limits) {
        return std::min(limits.maxBufferSize,limits.maxStorageBufferBindingSize);
    }
    bool prepare(At1VkDevice device,const At1VkLimits &limits,std::uint64_t bytes) {
        if (!device || !layout || !rect || !bytes || bytes>limit(limits)) return false;
        if (bytes<=capacity && group) return true;
        // Commit pixels and descriptor together. A failed resize retains the
        // previous allocation for a later retry but never publishes a new rect.
        SurfaceOverlay pending;
        const auto size=std::min(limit(limits),std::max<std::uint64_t>(bytes,1u<<20));
        pending.pixels=surface_buffer(device,size,At1VkBufferUsage_Storage);
        if (!pending.pixels) return false;
        pending.group=surface_group(device,layout,{
            {0,pending.pixels,0,AT1_VK_WHOLE_SIZE,nullptr,nullptr},
            {1,rect,0,sizeof(At1VkRect2D),nullptr,nullptr}});
        if (!pending.group) return false;
        std::swap(group,pending.group);
        std::swap(pixels,pending.pixels);
        capacity=size;
        return true;
    }
    const char *upload(At1VkDevice device,const At1VkLimits &limits,At1VkRect2D panel,const std::uint32_t *rgba) {
        on=false;
        if (!rgba || !panel.width || !panel.height) return nullptr;
        const auto texels=std::uint64_t(panel.width)*panel.height;
        if (texels>limit(limits)/4) return "overlay exceeds native buffer limits";
        if (!prepare(device,limits,texels*4)) return "cannot allocate overlay resources";
        static_assert(sizeof(panel)==16);
        if (!at1VkUploadBuffer(device,pixels,0,rgba,texels*4) ||
            !at1VkUploadBuffer(device,rect,0,&panel,sizeof panel)) return "native overlay upload failed";
        x=panel.x;y=panel.y;width=panel.width;height=panel.height;
        on=true;
        return nullptr;
    }

    native_video::PixelRect visible_rect(native_video::SceneExtent drawable) const {
        if (!on || !group || x>=drawable.width || y>=drawable.height) return {};
        return {x,y,std::min(width,drawable.width-x),std::min(height,drawable.height-y)};
    }
    void draw(At1VkRenderPass pass,const SurfacePrograms &programs,native_video::SceneExtent extent,
              native_video::PixelRect bounds) const {
        if (bounds.empty()) return;
        // Clip the viewport on shrink without changing the uploaded row stride.
        at1VkRenderPassSetScissorRect(pass,0,0,extent.width,extent.height);
        bind_surface_layer(pass,programs.overlay,group,bounds);
        at1VkRenderPassDraw(pass,3,1,0,0);
    }
};
} // namespace ps2::renderer::gpu
