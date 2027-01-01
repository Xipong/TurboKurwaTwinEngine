#pragma once
#include "native_parameter_arena.hpp"
#include "native_parameter_cache.hpp"
#include <at1/vulkan_scene.hpp>
#include <array>
#include <bit>
#include <memory>
#include <stdexcept>

namespace ps2::renderer::gpu {
class PosePages {
    using ModelSample=at1::vulkan_scene::ModelSample;
    static constexpr unsigned words=sizeof(ModelSample)/4;
    hw::NativeParameterArena<words,At1VkBufferUsage_Uniform,At1VkMemory_Upload,1024> arena_{"model transforms"};
    At1VkBuffer buffer_{};
    std::shared_ptr<At1VkDescriptorSetImpl> group_;
    using Words=std::array<std::uint32_t,words>;
    hw::NativeParameterCache<ModelSample,at1::vulkan_scene::ParameterBinding,16> cache_;
public:
    std::uint64_t misses{},reuses{};
    at1::vulkan_scene::ParameterBinding bind(At1VkDevice device,const at1::vulkan_scene::Painter &painter,const ModelSample &sample) {
        return bind(device,sample,[&](At1VkBuffer buffer) {return painter.materials().create_parameters(buffer,sizeof(ModelSample));});
    }
    template<class Create> at1::vulkan_scene::ParameterBinding bind(At1VkDevice device,const ModelSample &sample,Create create) {
        bool uploaded=false;
        const auto &binding=cache_.acquire(sample,[&] {
            const auto slice=arena_.upload(device,std::bit_cast<Words>(sample));
            if(buffer_!=slice.buffer) {
                auto set=create(slice.buffer);
                if (!set) throw std::runtime_error("bind model transform page");
                group_.reset(set,at1VkDescriptorSetRelease);
                buffer_=slice.buffer;
            }
            uploaded=true;
            return at1::vulkan_scene::ParameterBinding{group_,std::uint32_t(slice.offset)};
        });
        if(uploaded)++misses;
        else ++reuses;
        return binding;
    }
    void flush() {arena_.flush();}
};

} // namespace ps2::renderer::gpu
