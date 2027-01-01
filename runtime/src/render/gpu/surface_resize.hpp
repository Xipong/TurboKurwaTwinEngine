#pragma once
#include "native_parameter_arena.hpp"
#include "vulkan_descriptors.hpp"
#include <at1/vulkan_draw_calls.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>

namespace ps2::renderer::gpu::hw {
// Reproject owned attachments when drawable density or logical rows change.
// Raw integer depth and raster depth keep independent native representations.
class SurfaceResize {
public:
    struct Attachments {At1VkTexture color{},integer{},depth{};};
    struct Chart {std::uint32_t width{},height{};float x_scale{1};};
    struct RasterAttachments { At1VkTexture color{},depth{}; };
    struct RasterChart { std::uint32_t width{},height{},pitch{},rows{}; };

protected:
    At1VkDevice device_{};
    NativeParameterArena<12,At1VkBufferUsage_Uniform|At1VkBufferUsage_Storage> parameters_{"native surface resize"};
    At1VkRenderPipeline create_pipeline(At1VkRenderPipelineDescriptor &descriptor,
            std::span<const At1VkDescriptorSetLayoutEntry> entries,At1VkDescriptorSetLayout &bindings) {
        bindings=descriptors::layout(device_,entries);
        if(!bindings)throw std::runtime_error("Cannot create native surface descriptors");
        const auto layout=descriptors::single_set(device_,bindings);
        if(!layout)throw std::runtime_error("Cannot create native surface pipeline layout");
        descriptor.layout=layout.get();
        const auto result=at1VkDeviceCreateRenderPipeline(device_,&descriptor);
        if(!result)throw std::runtime_error("Cannot create native surface program");
        return result;
    }
private:
    struct Program {
        At1VkRenderPipeline pipeline{};
        At1VkDescriptorSetLayout layout{};
        void reset() {
            if(pipeline)at1VkRenderPipelineRelease(std::exchange(pipeline,nullptr));
            if(layout)at1VkDescriptorSetLayoutRelease(std::exchange(layout,nullptr));
        }
    };
    Program combined_,color_,depth_,raster_;
    std::uint64_t restore_buffer_limit_{};

    static std::uint32_t raster_depth_bits(std::uint32_t word) {
        const float z=std::bit_cast<float>(word);
        if (!(z>0.f))return 0;
        return z>=1.f ? std::bit_cast<std::uint32_t>(1.f) : word;
    }
    static void upload_plane(At1VkDevice device, At1VkEncoder encoder, At1VkTexture target,
                             At1VkImageAspect aspect, At1VkImageSize extent,
                             std::span<const std::uint32_t> samples,std::uint32_t top=0) {
        auto desc=At1VkBufferDescriptor{};
        desc.label={"native plane restore",20};
        desc.size=samples.size_bytes();
        desc.usage=At1VkBufferUsage_TransferSrc;
        desc.memory=At1VkMemory_Upload;
        using Buffer=std::unique_ptr<std::remove_pointer_t<At1VkBuffer>,decltype(&at1VkBufferRelease)>;
        Buffer buffer(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
        auto *mapped=buffer ? at1VkBufferHostPointer(buffer.get()) : nullptr;
        if (!mapped) throw std::runtime_error("Cannot map native restore plane");
        if constexpr(std::endian::native==std::endian::little) {
            if(aspect==At1VkImageAspect_Depth)
                std::ranges::transform(samples,static_cast<std::uint32_t *>(mapped),raster_depth_bits);
            else
                std::memcpy(mapped,samples.data(),samples.size_bytes());
        } else {
            auto *bytes=static_cast<std::uint8_t *>(mapped);
            for(auto word:samples) {
                if(aspect==At1VkImageAspect_Depth)word=raster_depth_bits(word);
                for(unsigned shift=0;shift<32;shift+=8)*bytes++=std::uint8_t(word>>shift);
            }
        }
        auto from=At1VkBufferSlice{};
        from.buffer=buffer.get();
        auto to=At1VkImageSlice{};
        to.texture=target;to.aspect=aspect;to.origin.y=top;
        if (!at1VkBufferFlush(buffer.get(),0,desc.size) ||
            !at1VkEncoderCopyBufferToTexture(encoder,&from,&to,&extent))
            throw std::runtime_error("Cannot record native plane restore");
    }
    static bool uniform_plane(std::span<const std::uint32_t> samples) {
        return std::memcmp(samples.data(),samples.data()+1,samples.size_bytes()-sizeof(std::uint32_t))==0;
    }
    // A transfer can target mip zero of an array or transfer-only image.
    // A load-op clear instead needs a single compatible attachment view.
    static bool clearable(At1VkTexture texture,At1VkTextureFormat format,At1VkTextureUsage usage) {
        return texture && at1VkTextureGetFormat(texture)==format &&
            (at1VkTextureGetUsage(texture)&usage) && at1VkTextureGetArrayLayers(texture)==1 &&
            at1VkTextureGetMipLevelCount(texture)==1;
    }
    static bool uniform_depth(std::span<const std::uint32_t> samples) {
        if(uniform_plane(samples))return true;
        const auto first=raster_depth_bits(samples.front());
        // Only the two saturated endpoints have more than one preimage.
        return (first==0 || first==0x3f800000u) && std::ranges::all_of(samples,
            [first](auto word){return raster_depth_bits(word)==first;});
    }
    static void clear_saved_planes(At1VkEncoder encoder,At1VkTexture color,At1VkTexture integer,
                                   At1VkTexture depth,std::uint32_t width,std::uint32_t height,
                                   std::uint32_t rgba,std::uint32_t raw,float floating) {
        std::array<At1VkRenderPassColorAttachment,2> colors{};
        unsigned n=0;
        if (color) {
            auto &attachment=colors[n++];
            attachment=At1VkRenderPassColorAttachment{};
            attachment.view=color;
            attachment.loadOp=At1VkLoadOp_Clear;attachment.storeOp=At1VkStoreOp_Store;
            attachment.clearValue={double(rgba&255u)/255,double((rgba>>8)&255u)/255,
                                   double((rgba>>16)&255u)/255,double(rgba>>24)/255};
        }
        if(integer) {
            auto &exact=colors[n++];
            exact=At1VkRenderPassColorAttachment{};
            exact.view=integer;exact.loadOp=At1VkLoadOp_Clear;exact.storeOp=At1VkStoreOp_Store;
            exact.clearValue.uint32[0]=raw;
        }
        auto z=At1VkRenderPassDepthStencilAttachment{};
        z.view=depth;z.depthLoadOp=At1VkLoadOp_Clear;z.depthStoreOp=At1VkStoreOp_Store;
        z.depthClearValue=floating;
        auto desc=At1VkRenderPassDescriptor{};
        desc.colorAttachments=colors.data();desc.colorAttachmentCount=n;desc.depthStencilAttachment=depth ? &z : nullptr;
        desc.renderArea[2]=width;desc.renderArea[3]=height;
        const auto pass=at1VkEncoderBeginRenderPass(encoder,&desc);
        if (!pass) throw std::runtime_error("Cannot clear constant saved surface planes");
        at1VkRenderPassEnd(pass);
    }
    void initialize_resize(bool raster_only) {
        descriptors::Shader shader(at1VkLoadShaderProgram(device_,At1VkShaderProgram_SurfaceResize),at1VkShaderModuleRelease);
        const auto module=shader.get();
        if(!module)throw std::runtime_error("Cannot load native surface resize");
        auto descriptor=At1VkRenderPipelineDescriptor{};
        descriptor.vertex.module=module;descriptor.vertex.entryPoint={"vertex",6};
        std::array<At1VkColorTargetState,2> targets{At1VkColorTargetState{},At1VkColorTargetState{}};
        targets[0].format=At1VkTextureFormat_RGBA8Unorm;targets[1].format=At1VkTextureFormat_R32Uint;
        auto fragment=At1VkFragmentState{};
        fragment.module=module;fragment.entryPoint={"fragment",8};
        fragment.targetCount=targets.size();fragment.targets=targets.data();descriptor.fragment=&fragment;
        auto depth=At1VkDepthStencilState{};
        depth.format=At1VkTextureFormat_D32Float;depth.depthWriteEnabled=1u;
        depth.depthCompare=At1VkCompareFunction_Always;descriptor.depthStencil=&depth;
        constexpr At1VkDescriptorSetLayoutEntry entries[]{
            {0,At1VkShaderStage_Fragment,At1VkDescriptor_SampledImage},
            {1,At1VkShaderStage_Fragment,At1VkDescriptor_SampledImage},
            {2,At1VkShaderStage_Fragment,At1VkDescriptor_SampledImage},
            {3,At1VkShaderStage_Fragment,At1VkDescriptor_UniformBuffer},
        };
        if (raster_only) {
            fragment.entryPoint={"raster",6};
            fragment.targetCount=1;
            const std::array raster_entries{entries[0],entries[2],entries[3]};
            raster_.pipeline=create_pipeline(descriptor,raster_entries,raster_.layout);
            return;
        }
        combined_.pipeline=create_pipeline(descriptor,entries,combined_.layout);
        descriptor.depthStencil=nullptr;
        fragment.entryPoint={"color_only",10};
        fragment.targetCount=1;
        const std::array color_entries{entries[0],entries[3]};
        color_.pipeline=create_pipeline(descriptor,color_entries,color_.layout);
        descriptor.depthStencil=&depth;
        fragment.entryPoint={"depth_only",10};
        fragment.targets=&targets[1];
        depth_.pipeline=create_pipeline(descriptor,std::span(entries).subspan(1),depth_.layout);
    }
    void require_ready(At1VkDevice device) const {
        if (device_!=device || !combined_.pipeline)
            throw std::logic_error("native surface programs must be prepared before recording");
    }
    void record(At1VkDevice device,At1VkEncoder encoder,Attachments source,Attachments destination,
                const std::array<std::uint32_t,12> &values) {
        std::array<At1VkDescriptorSetEntry,4> entries;
        for(unsigned i=0;i<entries.size();++i) {entries[i]=At1VkDescriptorSetEntry{};entries[i].binding=i;}
        entries[0].textureView=source.color;entries[1].textureView=source.integer;entries[2].textureView=source.depth;
        parameters_.upload(device,values).bind(entries[3]);
        parameters_.flush();
        auto descriptor=At1VkDescriptorSetDescriptor{};
        const bool depth_write=destination.depth!=nullptr;
        const bool color_write=destination.color!=nullptr;
        const std::array color_entries{entries[0],entries[3]};
        const std::array raster_entries{entries[0],entries[2],entries[3]};
        auto bindings=std::span<const At1VkDescriptorSetEntry>{entries};
        const Program *program=&combined_;
        if(!depth_write) {
            bindings=color_entries;program=&color_;
        } else if(!color_write) {
            bindings=bindings.subspan(1);program=&depth_;
        } else if(!destination.integer) {
            bindings=raster_entries;program=&raster_;
        }
        if (!program->pipeline)
            throw std::logic_error("native surface resize: incompatible attachments");
        descriptor.layout=program->layout;
        descriptor.entryCount=bindings.size();descriptor.entries=bindings.data();
        const auto group=at1VkDeviceCreateDescriptorSet(device,&descriptor);
        if(!group)throw std::runtime_error("Cannot bind native surface resize");
        std::array<At1VkRenderPassColorAttachment,2> colors;
        for(auto &color:colors) {
            color=At1VkRenderPassColorAttachment{};
            color.loadOp=At1VkLoadOp_DontCare;color.storeOp=At1VkStoreOp_Store;
        }
        colors[0].view=destination.color;colors[1].view=destination.integer;
        auto depth=At1VkRenderPassDepthStencilAttachment{};
        depth.view=destination.depth;depth.depthLoadOp=At1VkLoadOp_DontCare;depth.depthStoreOp=At1VkStoreOp_Store;
        auto pass_descriptor=At1VkRenderPassDescriptor{};
        pass_descriptor.label={"native surface resize",21};
        pass_descriptor.colorAttachmentCount=unsigned(color_write)+unsigned(destination.integer!=nullptr);
        pass_descriptor.colorAttachments=color_write ? colors.data() : &colors[1];
        pass_descriptor.depthStencilAttachment=depth_write ? &depth : nullptr;
        const auto pass=at1VkEncoderBeginRenderPass(encoder,&pass_descriptor);
        if(!pass) {
            at1VkDescriptorSetRelease(group);
            throw std::runtime_error("Cannot begin native surface resize");
        }
        at1VkRenderPassSetPipeline(pass,program->pipeline);
        at1VkRenderPassSetDescriptorSet(pass,0,group,0,nullptr);
        ::at1::vulkan_draw_calls::record();
        at1VkRenderPassDraw(pass,3,1,0,0);
        at1VkRenderPassEnd(pass);at1VkDescriptorSetRelease(group);
    }
public:
    SurfaceResize()=default;
    SurfaceResize(const SurfaceResize &)=delete;
    ~SurfaceResize() {reset();}
    void reset() {
        parameters_.reset();
        depth_.reset();color_.reset();combined_.reset();raster_.reset();
        device_=nullptr;
        restore_buffer_limit_=0;
    }
    void prepare(At1VkDevice device) {
        if(device_==device && combined_.pipeline)return;
        reset();device_=device;
        try {
            initialize_resize(false);
            auto limits=At1VkLimits{};
            if(at1VkDeviceGetLimits(device,&limits)!=At1VkStatus_Success)
                throw std::runtime_error("Cannot query native surface restore limits");
            restore_buffer_limit_=limits.maxBufferSize;
        } catch(...) {reset();throw;}
    }
    // A logical bank has a fixed pitch. A change of row count preserves the
    // overlapping rows and clears newly exposed ones using the raster shader.
    void draw_raster(At1VkDevice device,At1VkEncoder encoder,
                     RasterAttachments source,RasterChart from,RasterAttachments destination,RasterChart to) {
        if (!device || (device_ && device_!=device) || from.pitch!=to.pitch)
            throw std::logic_error("native surface resize: incompatible device or pitch");
        if (!raster_.pipeline) {
            device_=device;
            try {initialize_resize(true);}
            catch(...) {raster_.reset();throw;}
        }
        const auto bits=[](float f){return std::bit_cast<std::uint32_t>(f);};
        record(device,encoder,{source.color,nullptr,source.depth},{destination.color,nullptr,destination.depth},{
            bits(from.width),bits(from.height),bits(1),bits(from.rows),
            bits(to.width),bits(to.height),bits(1),bits(to.rows),
            bits(to.pitch),bits(to.rows),0,0});
    }
    void draw(At1VkDevice device,At1VkEncoder encoder,
              Attachments source,Chart from,Attachments destination,Chart to,std::optional<Chart> depth_chart={}) {
        const auto depth_from=depth_chart.value_or(from);
        require_ready(device);
        const std::array<std::uint32_t,12> values{
            std::bit_cast<std::uint32_t>(float(from.width)),std::bit_cast<std::uint32_t>(float(from.height)),
            std::bit_cast<std::uint32_t>(from.x_scale),0,
            std::bit_cast<std::uint32_t>(float(to.width)),std::bit_cast<std::uint32_t>(float(to.height)),
            std::bit_cast<std::uint32_t>(to.x_scale),0,
            std::bit_cast<std::uint32_t>(float(depth_from.width)),std::bit_cast<std::uint32_t>(float(depth_from.height)),
            std::bit_cast<std::uint32_t>(depth_from.x_scale),0};
        record(device,encoder,source,destination,values);
    }
    // Recorded work retains immutable upload buffers. In particular, restoring
    // another surface before submission cannot replace the first one's data.
    // Large attachments are split into full rows at the device buffer limit.
    void restore(At1VkDevice device,At1VkEncoder encoder,
                 Attachments destination,std::uint32_t width,std::uint32_t height,
                 std::span<const std::uint32_t> color,
                 std::span<const std::uint32_t> raw_depth,
                 std::span<const std::uint32_t> float_depth_bits) {
        const auto count=std::uint64_t(width)*height;
        const bool with_color=destination.color!=nullptr,with_depth=destination.depth!=nullptr;
        const bool with_raw=destination.integer!=nullptr;
        if(!device || !encoder || (!with_color && !with_depth) || (with_raw && !with_depth) ||
           !width || !height || (with_color && count!=color.size()) ||
           (with_raw ? count!=raw_depth.size() : !raw_depth.empty()) ||
           (with_depth && count!=float_depth_bits.size()))
            throw std::invalid_argument("Invalid native surface restore planes");
        require_ready(device);
        const auto rows=std::min<std::uint64_t>(height,restore_buffer_limit_/(4ull*width));
        if(!rows)throw std::runtime_error("Native surface restore row exceeds buffer limit");
        // The three attachment words are independent. Classify them after
        // their restore mapping; a varying raw integer plane need not disqualify
        // a constant companion and vice versa.
        const bool clear_color=clearable(destination.color,At1VkTextureFormat_RGBA8Unorm,At1VkTextureUsage_ColorAttachment)
            && uniform_plane(color);
        const bool clear_raw=clearable(destination.integer,At1VkTextureFormat_R32Uint,At1VkTextureUsage_ColorAttachment)
            && uniform_plane(raw_depth);
        const bool clear_depth=clearable(destination.depth,At1VkTextureFormat_D32Float,At1VkTextureUsage_DepthStencilAttachment)
            && uniform_depth(float_depth_bits);
        if(clear_color || clear_raw || clear_depth)
            clear_saved_planes(encoder,clear_color ? destination.color : nullptr,clear_raw ? destination.integer : nullptr,
                clear_depth ? destination.depth : nullptr,width,height,clear_color ? color.front() : 0,
                clear_raw ? raw_depth.front() : 0,clear_depth ? std::bit_cast<float>(raster_depth_bits(float_depth_bits.front())) : 0.f);
        if((!with_color || clear_color) && (!with_raw || clear_raw) && (!with_depth || clear_depth))return;
        for(std::uint32_t top=0;top<height;) {
            const auto n=std::min<std::uint32_t>(rows,height-top);
            const At1VkImageSize extent{width,n,1};
            const auto offset=std::size_t(top)*width,length=std::size_t(n)*width;
            if(with_color && !clear_color)
                upload_plane(device,encoder,destination.color,At1VkImageAspect_Auto,extent,color.subspan(offset,length),top);
            if(with_raw && !clear_raw)
                upload_plane(device,encoder,destination.integer,At1VkImageAspect_Auto,extent,raw_depth.subspan(offset,length),top);
            if(with_depth && !clear_depth)
                upload_plane(device,encoder,destination.depth,At1VkImageAspect_Depth,extent,float_depth_bits.subspan(offset,length),top);
            top+=n;
        }
    }
};
} // namespace ps2::renderer::gpu::hw
