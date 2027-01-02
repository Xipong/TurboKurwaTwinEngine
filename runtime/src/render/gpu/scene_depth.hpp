#pragma once
#include "native_depth_sync.hpp"
#include "scene_images.hpp"
#include "ps2/at1_hitch_history.hpp"
#include "ps2/at1_tail_trace.hpp"
#include <optional>
#include <vector>

namespace ps2::renderer::gpu::hw {


struct SeedDepthValue {
    std::uint16_t raw{};
    bool float_known{};
};
// The destination may be unquantized; retain every independent writer and
// never merge over a gap unless the floating image defines the whole plane.
enum class DepthAuthority { paired, paired_from_raster, raster, raster_and_raw_ceiling };

constexpr bool raw_depth_pending(DepthAuthority value) noexcept {
    return value==DepthAuthority::raster || value==DepthAuthority::raster_and_raw_ceiling;
}
// Copying or rolling back depth must transfer its domain and dirty samples
// together. They have no dependency on the physical image or encoder.
struct DepthContents {
    bool backdrop_depth_clear{};
    // Set only by a complete paired import/clear. Reconciliation from an
    // authored float or fixed-pipeline raster depth does not prove this map.
    bool exact_float_view = false;
    bool z16_range = false; // compatible native/raw depth domain, independent of exact float quantization
    bool z24_range = false;
    // D32 is authoritative after a native material/effect write. The integer
    // plane is an export for materials that actually consume integer depth,
    // not a second output of every native draw.
    DepthAuthority authority = DepthAuthority::paired;
    // An output can retain a uniform raw baseline without a physical R32
    // image. Native D32 writers describe their changes through the ordinary
    // dirty regions; the first raw attachment/read initializes that baseline.
    std::optional<std::uint32_t> deferred_integer_clear;
    bool sampled_integer_ = false;
    // Empty while pending means the source may have changed anywhere.
    scene_snapshot_batch::Rect dirty_integer_{};
    // A pending export from D32 can use a conservative envelope. With an
    // independent R32 plane the gaps still belong to that plane, so retain
    // each writer until the corresponding region has been exported.
    std::vector<scene_snapshot_batch::Rect> dirty_regions;
    static constexpr std::size_t raster_export_region_limit=64;
    bool has_independent_writes() const noexcept {
        return authority==DepthAuthority::raster_and_raw_ceiling && !dirty_regions.empty();
    }
    bool integer_pending() const noexcept { return raw_depth_pending(authority); }
    bool integer_pending_in(scene_snapshot_batch::Rect region) const noexcept {
        if (!integer_pending()) return false;
        if (!region.area() || !dirty_integer_.area()) return true;
        if (!scene_snapshot_batch::intersection(dirty_integer_,region).area()) return false;
        return dirty_regions.empty() || std::ranges::any_of(dirty_regions,[&](auto pending) {
            return scene_snapshot_batch::intersection(pending,region).area()!=0;
        });
    }
    void reset_dirty_integer(scene_snapshot_batch::Rect bounds={}) {
        dirty_integer_=bounds;
        dirty_regions.clear();
    }
    bool raster_supplies_integer() const noexcept {
        return authority==DepthAuthority::raster || authority==DepthAuthority::paired_from_raster ||
            (authority==DepthAuthority::paired && exact_float_view && z24_range);
    }
    std::uint32_t raw_upper_bound() const noexcept {
        return z16_range ? 0xffffu : z24_range ? 0xffffffu : ~0u;
    }
    bool raw_fits_mask(std::uint32_t mask) const noexcept {
        return mask==~0u || (mask==0xffffu && z16_range) || (mask==0xffffffu && z24_range);
    }
    bool supports_native_compare(std::uint32_t mask) const noexcept {
        // Ordinary materials order the canonical D32 values directly. A
        // fractional authored depth need not have an equivalent integer.
        return z16_range || (mask==0xffffffu && z24_range);
    }
    bool needs_depth_bounds(scene_snapshot_batch::Rect scissor) const noexcept {
        // A later raw read must keep independent values outside a bounded writer
        // even if this depth owner has not yet served its first integer read.
        if ((authority==DepthAuthority::paired && !raster_supplies_integer()) || has_independent_writes())return true;
        if (!sampled_integer_ || !integer_pending()) return sampled_integer_ && exact_float_view;
        const auto dirty=dirty_integer_;
        if (!dirty.area()) return false;
        return scissor.x<dirty.x || scissor.y<dirty.y ||
            scissor.x+scissor.w>dirty.x+dirty.w || scissor.y+scissor.h>dirty.y+dirty.h;
    }
    void adopt_copied_depth(const DepthContents &source) {
        const bool demanded=sampled_integer_;
        *this=source;
        sampled_integer_=demanded;
        deferred_integer_clear.reset();
    }
    void mark_native_depth_write(std::uint32_t mask=0xffffffu,bool quantized=false,
                                 scene_snapshot_batch::Rect bounds={}) {
        backdrop_depth_clear=false;
        if (!integer_pending()) {
            const bool derive=raster_supplies_integer() || (!bounds.area() && z24_range);
            authority=derive ? DepthAuthority::raster : DepthAuthority::raster_and_raw_ceiling;
            reset_dirty_integer(bounds);
            if (!derive && bounds.area()) dirty_regions.push_back(bounds);
        } else if (!bounds.area()) {
            reset_dirty_integer();
        } else if (dirty_integer_.area()) {
            using scene_snapshot_batch::intersection;
            if (has_independent_writes()) {
                auto &last=dirty_regions.back();
                const auto both=scene_snapshot_batch::unite(last,bounds);
                if (both.area()==last.area()+bounds.area()-intersection(last,bounds).area()) last=both;
                else dirty_regions.push_back(bounds);
            } else if (!dirty_regions.empty()) {
                if (intersection(dirty_integer_,bounds)==dirty_integer_) dirty_regions.clear();
                else if (std::ranges::none_of(dirty_regions,[&](auto region) {
                    return intersection(region,bounds)==bounds;
                })) {
                    auto prior=std::move(dirty_regions);
                    dirty_regions={bounds};
                    for (const auto region:prior)
                        scene_snapshot_batch::outside(region,bounds,[&](auto rest){dirty_regions.push_back(rest);});
                    if (dirty_regions.size()>raster_export_region_limit) dirty_regions.clear();
                }
            }
            dirty_integer_=scene_snapshot_batch::unite(dirty_integer_,bounds);
        }
        exact_float_view &= quantized;
        z16_range &= mask<=0xffffu;
        z24_range &= mask<=0xffffffu;
    }
    bool world_attachment_compare(std::uint32_t mask) const noexcept {
        // Z32 can saturate but still orders above a certified Z16 destination.
        return exact_float_view && supports_native_compare(mask);
    }
    void native_write(bool paired,std::uint32_t upper_bound,bool complete=false) noexcept {
        backdrop_depth_clear=complete && paired && !upper_bound;
        if (complete) {
            // The raw writer replaced every old integer and D32 sample.
            // Neither deferred exports nor the old input's range constrain
            // this new paired result.
            authority=DepthAuthority::paired;
            reset_dirty_integer();
            deferred_integer_clear.reset();
            exact_float_view=paired;
            z16_range=upper_bound<=0xffffu;
            z24_range=upper_bound<=0xffffffu;
            return;
        }
        if (authority==DepthAuthority::paired_from_raster && (!paired || upper_bound>0xffffffu))
            authority=DepthAuthority::paired;
        exact_float_view &= paired;
        z16_range &= upper_bound<=0xffffu;
        z24_range &= upper_bound<=0xffffffu;
    }

    void export_regions(scene_snapshot_batch::Rect extent,scene_snapshot_batch::Rect requested,auto publish) {
        if (!integer_pending_in(requested)) return;
        const auto dirty=dirty_integer_.area() ? dirty_integer_ : extent;
        const auto box=requested.area() ? scene_snapshot_batch::intersection(dirty,requested) : dirty;
        if (!box.area())return;
        const bool raster=authority==DepthAuthority::raster;
        if (!dirty_regions.empty() || (raster && box!=dirty)) {
            const auto prior=dirty_regions.empty() ? std::span(&dirty,1) :
                std::span<const scene_snapshot_batch::Rect>(dirty_regions);
            std::vector<scene_snapshot_batch::Rect> exported,remaining;
            for (const auto region:prior) {
                const auto part=scene_snapshot_batch::intersection(region,box);
                if (part.area()) {
                    // Only disjoint D32-derived regions may be coalesced. Independent
                    // writes can overlap, and each must preserve the untouched gaps.
                    if (raster) exported.push_back(part);
                    else publish(part);
                }
                scene_snapshot_batch::outside(region,part,[&](auto rest){remaining.push_back(rest);});
            }
            if (raster) scene_snapshot_batch::emit_copy_regions(exported,publish);
            dirty_regions=std::move(remaining);
            dirty_integer_={};
            for (const auto rest:dirty_regions) dirty_integer_=scene_snapshot_batch::unite(dirty_integer_,rest);
            if (raster && dirty_regions.size()>raster_export_region_limit) dirty_regions.clear();
        } else {
            publish(box);
            dirty_integer_={};
            if(box!=dirty)scene_snapshot_batch::outside(dirty,box,[&](auto rest) {
                dirty_integer_=scene_snapshot_batch::unite(dirty_integer_,rest);
            });
        }
        if (!dirty_integer_.area())authority=raster ? DepthAuthority::paired_from_raster : DepthAuthority::paired;
    }
};

struct SceneSeed {
    SceneSeed()=default;
    SceneSeed(const SceneSeed &)=delete;
    SceneSeed &operator=(const SceneSeed &)=delete;
    At1VkTexture color{},depth{},exact{};
    std::uint64_t content_key{},revision{};
    bool exact_float_view{},z16_range{},z24_range{};
    DepthAuthority authority=DepthAuthority::paired;
    std::optional<SeedDepthValue> known_depth;
    ~SceneSeed() {
        for (auto t:{color,depth,exact}) if(t) at1VkTextureRelease(t);
    }
    struct PlanePlan {
        std::optional<SeedDepthValue> known;
        bool derive{};
        bool exact() const { return !known && !derive; }
        bool depth() const { return !known || !known->float_known; }
        unsigned pixel_bytes() const { return 4*(1u+exact()+depth()); }
    };
    unsigned pixel_bytes() const { return 4*(bool(color)+bool(exact)+bool(depth)); }
    // A feedback consumer owns a fresh or uniquely reusable slot. Allocate
    // all required planes before replacing the previous resource backing.
    bool prepare(At1VkDevice device,At1VkImageSize extent,PlanePlan plan) {
        using Texture=std::unique_ptr<std::remove_pointer_t<At1VkTexture>,decltype(&at1VkTextureRelease)>;
        auto desc=At1VkTextureDescriptor{};
        desc.size=extent;
        desc.usage=At1VkTextureUsage_TransferSrc|At1VkTextureUsage_TransferDst;
        const auto allocate=[&](bool missing,At1VkTextureFormat format) {
            desc.format=format;
            return Texture{missing ? at1VkDeviceCreateTexture(device,&desc) : nullptr,at1VkTextureRelease};
        };
        const bool copy_exact=plan.exact(),copy_depth=plan.depth();
        Texture next_color(nullptr,at1VkTextureRelease),next_exact(nullptr,at1VkTextureRelease),next_depth(nullptr,at1VkTextureRelease);
        next_color=allocate(!color,At1VkTextureFormat_RGBA8Unorm);
        next_exact=allocate(copy_exact && !exact,At1VkTextureFormat_R32Uint);
        next_depth=allocate(copy_depth && !depth,At1VkTextureFormat_D32Float);
        if(!(color || next_color) || (copy_exact && !(exact || next_exact)) ||
           (copy_depth && !(depth || next_depth)))
            return false;
        if(next_color) color=next_color.release();
        if(next_exact) exact=next_exact.release();
        if(next_depth) depth=next_depth.release();
        if(!copy_exact && exact) at1VkTextureRelease(std::exchange(exact,nullptr));
        if(!copy_depth && depth) at1VkTextureRelease(std::exchange(depth,nullptr));
        known_depth=plan.known;
        // Rewriting a pooled allocation starts a new content version
        // before any transfer is recorded, even if the encoder is dropped.
        ++revision;
        return true;
    }
};

inline bool clear_depth_planes(At1VkEncoder encoder,At1VkTexture raw,At1VkTexture floating,std::uint32_t value,
                        scene_snapshot_batch::Rect area={},At1VkText label={}) {
    if (!raw && !floating)return true;
    auto exact=At1VkRenderPassColorAttachment{};
    exact.view=raw;exact.loadOp=At1VkLoadOp_Clear;exact.storeOp=At1VkStoreOp_Store;
    exact.clearValue.uint32[0]=value;
    auto depth=At1VkRenderPassDepthStencilAttachment{};
    depth.view=floating;depth.depthLoadOp=At1VkLoadOp_Clear;depth.depthStoreOp=At1VkStoreOp_Store;
    depth.depthClearValue=float(value)/16777216.f;
    auto desc=At1VkRenderPassDescriptor{};
    desc.label=label;
    desc.colorAttachmentCount=raw ? 1 : 0;
    desc.colorAttachments=raw ? &exact : nullptr;
    desc.depthStencilAttachment=floating ? &depth : nullptr;
    desc.renderArea[0]=area.x;desc.renderArea[1]=area.y;
    desc.renderArea[2]=area.w;desc.renderArea[3]=area.h;
    const auto pass=at1VkEncoderBeginRenderPass(encoder,&desc);
    if (!pass)return false;
    at1VkRenderPassEnd(pass);
    return true;
}

// Device binds the current execution context. Image ownership stays with
// the shared depth allocation, not any one color generation or recorder.
template<class Device>
struct SceneDepthPlanes : DepthContents {
    std::array<SceneCheckpointPlane,2> checkpoint_z;
    void adopt_copied_depth(const DepthContents &source) {
        checkpoint_z={};
        DepthContents::adopt_copied_depth(source);
    }
    void mark_native_depth_write(std::uint32_t mask=0xffffffu,bool quantized=false,
                                 scene_snapshot_batch::Rect bounds={}) {
        checkpoint_z={};
        DepthContents::mark_native_depth_write(mask,quantized,bounds);
    }
    void native_write(bool paired,std::uint32_t upper_bound,bool complete=false) noexcept {
        checkpoint_z={};
        DepthContents::native_write(paired,upper_bound,complete);
    }
    bool allocate_integer(unsigned width,unsigned height,std::uint64_t trace_source=0,At1VkEncoder encoder=nullptr);
    // Create storage for an attachment without unnecessarily publishing
    // pending D32 changes that this attachment does not read or overwrite.
    // A complete raw read can initialize directly from an authoritative D32
    // plane instead of clearing a baseline that it immediately overwrites.
    void materialize_integer(At1VkEncoder,unsigned width,unsigned height,At1VkTexture floating=nullptr,
                             bool full_raster_read=false);
    // The caller must close attachment passes first. Replay supplies its
    // private D32 output; its exact-depth owner has no second float texture.
    void ensure_integer(At1VkEncoder,unsigned width,unsigned height,At1VkTexture floating=nullptr,
                        scene_snapshot_batch::Rect requested={});
    // Field writes quantized 16-bit depth to both planes. A deferred 24-bit
    // export therefore remains valid across the complete ordered fold.
    bool field_reads_raster(At1VkEncoder encoder,unsigned width,unsigned height,At1VkTexture floating,
                           scene_snapshot_batch::Rect bounds,bool gather_now) {
        if (gather_now && authority==DepthAuthority::raster &&
            (at1VkTextureGetUsage(floating)&At1VkTextureUsage_Sampled))return true;
        ensure_integer(encoder,width,height,floating,bounds);
        return false;
    }
    void native_clear() noexcept {
        checkpoint_z={};
        exact_float_view=z16_range=z24_range=true;
        reset_dirty_integer();
        authority=DepthAuthority::paired;
        deferred_integer_clear=integer ? std::nullopt : std::optional<std::uint32_t>{0};
    }
    At1VkTexture texture{};
    At1VkTexture integer{}, snapshot{};
    // A deferred allocation can survive the private recording that first
    // requested it. Its initial layout belongs to this image, even when that
    // encoder or upload stream is abandoned before submission.
    ::at1::vulkan::UploadReceipt integer_initialization;
    // Until that initialization is submitted, the first clear/export belongs
    // to its recorder too. Keep the virtual representation so a different
    // recorder can retry the contents in this same allocation after an abort.
    struct IntegerMaterialization {
        std::uint64_t recording;
        DepthContents original;
        IntegerMaterialization(const DepthContents &depth,std::uint64_t id):recording(id),original(depth) {}
        static void restore(DepthContents &depth,IntegerMaterialization saved) noexcept {
            depth=std::move(saved.original);
        }
    };
    std::unique_ptr<IntegerMaterialization> integer_materialization;
    At1VkTexture snapshot_destination() {
        if (!snapshot) snapshot=feedback_image(Device::device(),at1VkTextureGetWidth(integer),
            at1VkTextureGetHeight(integer),At1VkTextureFormat_R32Uint);
        return snapshot;
    }
    At1VkDescriptorSet local_input{};
    NativeDepthSync::CachedGroup export_binding;
    ~SceneDepthPlanes() {
        if (local_input)at1VkDescriptorSetRelease(local_input);
        export_binding.reset();
        if (snapshot) at1VkTextureRelease(snapshot);
        if (integer) at1VkTextureRelease(integer);
        if (texture) at1VkTextureRelease(texture);
    }
};

template<class Device>
bool SceneDepthPlanes<Device>::allocate_integer(unsigned width,unsigned height,std::uint64_t trace_source,At1VkEncoder encoder) {
    if(integer) {
        if(encoder)integer_initialization.use(encoder);
        return true;
    }
    if(!width || !height)return false;
    auto desc=At1VkTextureDescriptor{};
    desc.size={width,height,1};desc.format=At1VkTextureFormat_R32Uint;
    desc.usage=At1VkTextureUsage_ColorAttachment|At1VkTextureUsage_Sampled|
        At1VkTextureUsage_Storage|At1VkTextureUsage_TransferSrc|At1VkTextureUsage_TransferDst;
    if(Device::integer_input())desc.usage|=At1VkTextureUsage_InputAttachment;
    const hitch_history::Scope allocate(trace_source ? "display-bank-allocate-integer-depth" : nullptr,
        "graphics",trace_source,width,height,std::chrono::microseconds(250));
    if(encoder) {
        ::at1::vulkan::UploadStream initializer(Device::device());
        auto capture=initializer.capture();
        using Image=std::unique_ptr<std::remove_pointer_t<At1VkTexture>,decltype(&at1VkTextureRelease)>;
        Image image(at1VkDeviceCreateTexture(Device::device(),&desc),at1VkTextureRelease);
        if(!image)return false;
        auto receipt=capture.seal();
        receipt.use(encoder);
        integer_initialization=std::move(receipt);
        integer=image.release();
    } else integer=at1VkDeviceCreateTexture(Device::device(),&desc);
    return integer!=nullptr;
}

template<class Device>
void SceneDepthPlanes<Device>::materialize_integer(At1VkEncoder encoder,unsigned width,unsigned height,At1VkTexture floating,
                                     bool full_raster_read) {
    const auto recording=!integer || integer_materialization ? at1VkEncoderGetRecordingId(encoder) : 0;
    bool retry=false;
    if(integer) {
        if(!integer_initialization.pending())integer_materialization.reset();
        else if(integer_materialization && integer_materialization->recording!=recording) {
            IntegerMaterialization::restore(*this,*integer_materialization);
            retry=true;
        }
        integer_initialization.use(encoder);
        if(!retry)return;
    }
    if(!floating)floating=texture;
    if(!encoder || !floating)throw std::logic_error("Integer depth materialization has no recorder or D32 owner");
    if(!deferred_integer_clear && !raster_supplies_integer())
        throw std::logic_error("Independent integer depth has no retained raw representation");
    if(!integer) {
        auto materialization=std::make_unique<IntegerMaterialization>(*this,recording);
        if(!allocate_integer(width,height,0,encoder))throw std::runtime_error("Cannot allocate demanded integer depth");
        integer_materialization=std::move(materialization);
    }
    try {
        if(deferred_integer_clear && !(full_raster_read && authority==DepthAuthority::raster)) {
            if(!clear_depth_planes(encoder,integer,nullptr,*deferred_integer_clear))
                throw std::runtime_error("Cannot initialize demanded integer depth");
            deferred_integer_clear.reset();
        } else {
            // A D32-only import has no separately retained raw baseline. A
            // full raw read also needs every raster-derived texel immediately,
            // so its export initializes the image without a preceding clear.
            Device::sync().sync_authored_depth(encoder,floating,integer,{0,0,width,height},true,export_binding);
            deferred_integer_clear.reset();
            authority=DepthAuthority::paired_from_raster;
            reset_dirty_integer();
            // This export already served an integer consumer. Preserve its
            // demand so later native writers retain bounded export regions.
            sampled_integer_=true;
        }
        integer_materialization->recording=recording;
    } catch(...) {
        IntegerMaterialization::restore(*this,std::move(*integer_materialization));
        integer_materialization.reset();
        export_binding.reset();
        integer_initialization={};
        at1VkTextureRelease(std::exchange(integer,nullptr));
        throw;
    }
}

template<class Device>
void SceneDepthPlanes<Device>::ensure_integer(At1VkEncoder encoder,unsigned width,unsigned height,At1VkTexture floating,
                               scene_snapshot_batch::Rect requested) {
    const scene_snapshot_batch::Rect extent{0,0,width,height};
    const bool full_read=!requested.area() || scene_snapshot_batch::intersection(extent,requested)==extent;
    materialize_integer(encoder,width,height,floating,full_read);
    // A resident paired image still has a raw consumer. Keep that demand
    // when the next native writer chooses how tightly to track dirty depth.
    if (!integer_pending()) {
        sampled_integer_=true;
        return;
    }
    const auto frame=tail_trace::source_frame;
    const bool trace=tail_trace::includes(frame);
    const auto begin=trace ? tail_trace::Clock::now() : tail_trace::Clock::time_point{};
    if (!floating) floating=texture;
    if (!encoder || !floating || !integer || !width || !height)
        throw std::runtime_error("Native integer depth export has no source");
    // One descriptor belongs to this exact-depth owner. Repeated samples of
    // the same private D32 output reuse it; a different view replaces it.
    sampled_integer_=true;
    const bool raster=authority==DepthAuthority::raster;
    std::uint64_t pixels=0;
    const auto publish=[&](auto part) {
        Device::sync().sync_authored_depth(encoder,floating,integer,part,raster,export_binding);
        pixels+=part.area();
    };
    export_regions(extent,requested,publish);
    if (trace && pixels) tail_trace::event("scene-depth-export",frame,raster,pixels,begin,tail_trace::Clock::now());
}

} // namespace ps2::renderer::gpu::hw
