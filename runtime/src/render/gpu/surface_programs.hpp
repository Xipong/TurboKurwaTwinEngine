#pragma once

#include "vulkan_descriptors.hpp"
#include "ps2/presentation_blit.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <future>
#include <vector>
#include <span>
#include <string_view>

namespace ps2::renderer::gpu {

// The index is the public window setting, independent of Vulkan enum values.
struct SurfaceMode {
    std::string_view name;
    At1VkPresentMode mode;
};
inline constexpr SurfaceMode surface_modes[] = {
    {"auto", At1VkPresentMode_Undefined}, {"fifo", At1VkPresentMode_Fifo},
    {"mailbox", At1VkPresentMode_Mailbox}, {"immediate", At1VkPresentMode_Immediate},
    {"relaxed", At1VkPresentMode_FifoRelaxed}
};

inline constexpr int surface_mode_index(std::string_view name) {
    if (name.empty()) return 0;
    for (unsigned i = 0; i < std::size(surface_modes); ++i)
        if (surface_modes[i].name == name) return int(i);
    return -1;
}

inline constexpr std::span<const At1VkPresentMode> offered_modes(const At1VkSurfaceCapabilities &caps) {
    return {caps.presentModes, caps.presentModeCount};
}

// Only Auto negotiates a mode. Explicit requests can be rejected on live
// Apply or retried with Auto when the owner attaches a new surface.
inline constexpr At1VkPresentMode choose_surface_mode(const At1VkSurfaceCapabilities &caps, int request) {
    const auto modes = offered_modes(caps);
    const auto offered = [&](At1VkPresentMode mode) { return std::ranges::find(modes, mode) != modes.end(); };
    if (request < 0 || request >= int(std::size(surface_modes))) return At1VkPresentMode_Undefined;
    if (request) {
        const auto mode = surface_modes[request].mode;
        return offered(mode) ? mode : At1VkPresentMode_Undefined;
    }
    for (const auto mode : {At1VkPresentMode_Mailbox, At1VkPresentMode_Fifo})
        if (offered(mode)) return mode;
    return At1VkPresentMode_Undefined;
}

inline const char *acquire_status_name(unsigned status) {
    switch (status) {
    case At1VkAcquireResult_Ready: return "SuccessOptimal";
    case At1VkAcquireResult_Suboptimal: return "SuccessSuboptimal";
    case At1VkAcquireResult_Timeout: return "Timeout";
    case At1VkAcquireResult_Outdated: return "Outdated";
    case At1VkAcquireResult_Lost: return "Lost";
    case At1VkAcquireResult_Error: return "Error";
    case At1VkAcquireResult_Occluded: return "Occluded";
    default: return "unknown";
    }
}

inline At1VkSampler create_blit_sampler(At1VkDevice device) {
    auto sampler=At1VkSamplerDescriptor{};
    sampler.minFilter=sampler.magFilter=At1VkFilterMode_Nearest;
    sampler.addressModeU=sampler.addressModeV=At1VkAddressMode_ClampToEdge;
    return at1VkDeviceCreateSampler(device,&sampler);
}

inline At1VkDescriptorSetLayout create_blit_layout(At1VkDevice device) {
    return descriptors::layout(device,{
        {0,At1VkShaderStage_Fragment,At1VkDescriptor_Sampler},
        {1,At1VkShaderStage_Vertex|At1VkShaderStage_Fragment,At1VkDescriptor_UniformBuffer},
        {2,At1VkShaderStage_Fragment,At1VkDescriptor_SampledImage},
    });
}

inline At1VkDescriptorSetLayout create_overlay_layout(At1VkDevice device) {
    return descriptors::layout(device,{
        {0,At1VkShaderStage_Fragment,At1VkDescriptor_StorageBuffer},
        {1,At1VkShaderStage_Fragment,At1VkDescriptor_UniformBuffer},
    });
}

// One set per swapchain format. Each stage can prepare its own slots on
// another thread while the owner holds the unpublished candidate.
struct SurfacePrograms {
    explicit SurfacePrograms(At1VkTextureFormat value) : format(value) {}
    SurfacePrograms(const SurfacePrograms &)=delete;
    ~SurfacePrograms() {
        for(auto handle:{blit,native_size,area,double_area,window,overlay,field_marker})
            if(handle)at1VkRenderPipelineRelease(handle);
    }
    const At1VkTextureFormat format;
    At1VkRenderPipeline blit{},native_size{},area{},double_area{},window{},overlay{},field_marker{};

    bool unorm8() const {
        return format == At1VkTextureFormat_BGRA8Unorm || format == At1VkTextureFormat_RGBA8Unorm;
    }
    At1VkRenderPipeline select(const native_video::BlitParams &params, unsigned width, unsigned height) const {
        switch (params.pipeline(unorm8(), width, height)) {
        case native_video::BlitPipeline::point_sample: return native_size;
        case native_video::BlitPipeline::fractional_area: if (area) return area; break;
        case native_video::BlitPipeline::double_area: if (double_area) return double_area; break;
        case native_video::BlitPipeline::general: break;
        }
        return blit;
    }
};

struct SurfaceFragment {
    const char *entry;
    At1VkRenderPipeline SurfacePrograms::*slot;
    const char *vertex="vs";
    bool unorm_only{};
};

// A shader and its binding layout belong to the device, across format changes.
struct SurfaceShader {
    descriptors::Shader module{nullptr,at1VkShaderModuleRelease};
    descriptors::PipelineLayout layout{nullptr,at1VkPipelineLayoutRelease};

    bool prepare(At1VkDevice device,At1VkShaderProgram program,At1VkDescriptorSetLayout bindings,
                 SurfacePrograms &pending,std::initializer_list<SurfaceFragment> fragments,bool blending) {
        if(!module)module.reset(at1VkLoadShaderProgram(device,program));
        if(!layout)layout=descriptors::single_set(device,bindings);
        if(!module || !layout)return false;
        At1VkColorTargetState color{};
        color.blend.blendEnable=blending;
        color.blend.srcColorBlendFactor=At1VkBlendFactor_SrcAlpha;
        color.blend.dstColorBlendFactor=color.blend.dstAlphaBlendFactor=At1VkBlendFactor_OneMinusSrcAlpha;
        color.format=pending.format;
        auto fragment=At1VkFragmentState{};
        fragment.module=module.get();fragment.targetCount=1;fragment.targets=&color;
        auto desc=At1VkRenderPipelineDescriptor{};
        desc.layout=layout.get();desc.vertex.module=module.get();desc.fragment=&fragment;
        for(const auto &[entry,slot,vertex,unorm_only]:fragments) {
            if(unorm_only && !pending.unorm8())continue;
            desc.vertex.entryPoint=at1VkText(vertex);
            fragment.entryPoint=at1VkText(entry);
            pending.*slot=at1VkDeviceCreateRenderPipeline(device,&desc);
            if(!(pending.*slot))return false;
        }
        return true;
    }

    bool prepare_blit(At1VkDevice device,At1VkDescriptorSetLayout bindings,SurfacePrograms &pending) {
        return prepare(device,At1VkShaderProgram_Blit,bindings,pending,
            {{"fs",&SurfacePrograms::blit},{"fs_native_size",&SurfacePrograms::native_size},
             {"fs_area",&SurfacePrograms::area,"vs_area",true},
             {"fs_double_area",&SurfacePrograms::double_area,"vs",true}},false);
    }
};
// One device and immutable descriptor layouts per cache. The recording
// owner selects formats; candidate pipelines never escape before the join.
class SurfaceProgramCache {
    SurfaceShader blit_,window_,overlay_;
    std::vector<std::unique_ptr<SurfacePrograms>> programs_;
public:
    bool empty() const {return programs_.empty();}
    std::size_t size() const {return programs_.size();}
    void clear() {
        programs_.clear();
        blit_={};window_={};overlay_={};
    }
    const SurfacePrograms *select(At1VkDevice device,At1VkTextureFormat format,
            At1VkDescriptorSetLayout blit,At1VkDescriptorSetLayout overlay,
            At1VkDescriptorSetLayout window=nullptr,bool marker=false) {
        for(const auto &p:programs_)
            if(p->format==format && bool(p->window)==bool(window) && bool(p->field_marker)==marker)return p.get();
        auto pending=std::make_unique<SurfacePrograms>(format);
        const auto prepare_blit=[&]{return blit_.prepare_blit(device,blit,*pending);};
        const auto prepare_overlay=[&]{
            if(marker)return overlay_.prepare(device,At1VkShaderProgram_Overlay,overlay,*pending,
                {{"fs",&SurfacePrograms::overlay},{"fs_marker",&SurfacePrograms::field_marker,"vs_marker"}},true);
            return overlay_.prepare(device,At1VkShaderProgram_Overlay,overlay,*pending,{{"fs",&SurfacePrograms::overlay}},true);
        };
        if(window) {
            auto copy=std::async(std::launch::async,prepare_blit);
            auto ui=std::async(std::launch::async,[&]{
                return window_.prepare(device,At1VkShaderProgram_WindowUi,window,*pending,{{"fs",&SurfacePrograms::window}},true);
            });
            const bool ready=prepare_overlay();
            const bool copied=copy.get(),drawn=ui.get();
            if(!ready || !copied || !drawn)return nullptr;
        } else if(!prepare_blit() || !prepare_overlay())return nullptr;
        return programs_.emplace_back(std::move(pending)).get();
    }
};
} // namespace ps2::renderer::gpu
