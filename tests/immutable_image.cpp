#include <at1/immutable_image.hpp>
#include <at1/texture_sampling.hpp>
#include <at1/vulkan_upload_stream.hpp>
#include "../runtime/src/render/gpu/checkpoint_planes.hpp"
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string_view>

// The renderer shares these records with ash without repacking the fields.
static_assert(sizeof(At1VkAttachmentBlend)==32 && alignof(At1VkAttachmentBlend)==4);
static_assert(offsetof(At1VkAttachmentBlend,colorWriteMask)==28);
static_assert(sizeof(At1VkStencilOpState)==28 && alignof(At1VkStencilOpState)==4);
static_assert(offsetof(At1VkStencilOpState,compareMask)==16);
static_assert(sizeof(At1VkClearColor)==16 && alignof(At1VkClearColor)==4);

namespace {
using namespace at1::texture_sampling;
using Key=ImmutableImageKey<>;
using Words=std::array<std::uint32_t,8>;

void check(bool ok,const char *why) {
    if(!ok)throw std::runtime_error(why);
}

At1VkBuffer buffer(At1VkDevice device,unsigned bytes,At1VkBufferUsage usage,At1VkMemory memory) {
    auto desc=At1VkBufferDescriptor{};
    desc.size=bytes;desc.usage=usage;desc.memory=memory;
    auto result=at1VkDeviceCreateBuffer(device,&desc);
    check(result,"buffer");
    return result;
}

At1VkCommandBuffer finish(At1VkEncoder encoder) {
    auto command=at1VkEncoderFinish(encoder);
    at1VkEncoderRelease(encoder);
    check(command,"finish");
    return command;
}

// Requires the Vulkan archive built with --features shader-fixtures.
void sampling_precision(At1VkDevice device) {
    auto module=at1VkLoadShaderProgram(device,At1VkShaderProgram_FixtureTextureSampler);
    check(module,"load sampling fixture");
    const At1VkDescriptorSetLayoutEntry binding{1,At1VkShaderStage_Compute,At1VkDescriptor_StorageBuffer};
    const At1VkDescriptorSetLayoutDescriptor layout_desc{1,&binding};
    auto layout=at1VkDeviceCreateDescriptorSetLayout(device,&layout_desc);
    const At1VkPipelineLayoutDescriptor pipeline_layout_desc{1,&layout};
    auto pipeline_layout=at1VkDeviceCreatePipelineLayout(device,&pipeline_layout_desc);
    At1VkComputePipelineDescriptor desc{};
    desc.layout=pipeline_layout;
    desc.compute={module,at1VkText("precision_probe")};
    auto pipeline=at1VkDeviceCreateComputePipeline(device,&desc);
    check(pipeline,"sampling pipeline");

    // One ULP above 47/48, identity extent, and a sample just below alpha 63.5.
    const Words input{0x3f7aaaac,192,0,0x3f808001};
    auto data=buffer(device,sizeof input,At1VkBufferUsage_Storage|At1VkBufferUsage_TransferSrc|
                     At1VkBufferUsage_TransferDst,At1VkMemory_Device);
    auto output=buffer(device,sizeof input,At1VkBufferUsage_TransferDst,At1VkMemory_Readback);
    check(at1VkUploadBuffer(device,data,0,input.data(),sizeof input),"sampling inputs");
    const At1VkDescriptorSetEntry entry{1,data};
    const At1VkDescriptorSetDescriptor set_desc{layout,1,&entry};
    auto set=at1VkDeviceCreateDescriptorSet(device,&set_desc);
    check(set,"sampling set");
    auto encoder=at1VkBeginEncoding(device);
    const At1VkComputeDispatch dispatch{pipeline,{{set,0,nullptr}},{1,1,1}};
    const At1VkComputeUse use{data,nullptr,true};
    at1VkEncoderDispatch(encoder,&dispatch,1,&use,1);
    at1VkEncoderCopyBufferToBuffer(encoder,data,0,output,0,sizeof input);
    auto command=finish(encoder);
    auto ticket=at1VkSubmit(device,1,&command);
    at1VkCommandBufferRelease(command);
    check(ticket && at1VkDevicePoll(device,true,&ticket) &&
          at1VkBufferInvalidate(output,0,sizeof input),"sampling readback");
    Words result{};
    std::memcpy(result.data(),at1VkBufferHostPointer(output),sizeof result);
    at1VkDescriptorSetRelease(set);
    at1VkBufferRelease(output);
    at1VkBufferRelease(data);
    at1VkComputePipelineRelease(pipeline);
    at1VkPipelineLayoutRelease(pipeline_layout);
    at1VkDescriptorSetLayoutRelease(layout);
    at1VkShaderModuleRelease(module);
    check(result[0]==0x64362615,"signed edge half tie");
    check(result[1]==0x64362515 && result[2]==0x64362515,"nearby and ordinary bilinear samples");
    check(result[3]==0x3f684828,"alpha below threshold");
    check(result[4]==0x3f800000 && result[5]==0x3f800000,"unit canvas scale");
    // Non-identity division still permits reciprocal multiplication (one ULP).
    check(result[6]>=0x3effffff && result[6]<=0x3f000001,"resized canvas scale");
    std::puts("PASS signed edge rounding, alpha threshold and per-axis canvas scale");
}

void byte_transfers(At1VkDevice device) {
    constexpr auto both=At1VkBufferUsage_TransferSrc|At1VkBufferUsage_TransferDst;
    auto data=buffer(device,11,both,At1VkMemory_Device);
    auto output=buffer(device,15,At1VkBufferUsage_TransferDst,At1VkMemory_Readback);
    const std::uint8_t bytes[]{0,1,2,3,4,5,6,7,8,9,10};
    check(at1VkUploadBuffer(device,data,0,bytes,sizeof bytes),"odd buffer size");
    check(at1VkUploadBuffer(device,data,1,bytes+6,3),"unaligned buffer upload");

    auto desc=At1VkTextureDescriptor{};
    desc.size={3,2,2};
    desc.format=At1VkTextureFormat_R8Unorm;
    desc.usage=At1VkTextureUsage_TransferDst|At1VkTextureUsage_TransferSrc|At1VkTextureUsage_Sampled;
    auto image=at1VkDeviceCreateTexture(device,&desc);
    check(image,"R8 array");
    auto slice=At1VkImageSlice{};
    slice.texture=image;
    const std::uint8_t rows[]{11,12,13,99,14,15,16,99,99,99,99,99,17,18,19,99,20,21,22};
    const At1VkBufferPitch pitch{0,4,3};
    check(at1VkUploadTexture(device,&slice,rows,sizeof rows,&pitch,&desc.size),"strided R8 upload");

    auto encoder=at1VkBeginEncoding(device);
    // Adjacent ranges in one buffer. The second copy consumes the first.
    at1VkEncoderCopyBufferToBuffer(encoder,data,1,data,4,3);
    at1VkEncoderCopyBufferToBuffer(encoder,data,4,output,0,3);
    auto dst=At1VkBufferSlice{};
    dst.buffer=output;
    dst.layout.offset=3;
    at1VkEncoderCopyTextureToBuffer(encoder,&slice,&dst,&desc.size);
    auto command=finish(encoder);
    auto ticket=at1VkSubmit(device,1,&command);
    at1VkCommandBufferRelease(command);
    const std::uint8_t expected[]{6,7,8,11,12,13,14,15,16,17,18,19,20,21,22};
    check(ticket && at1VkDevicePoll(device,true,&ticket) &&
          at1VkBufferInvalidate(output,0,sizeof expected),"byte readback");
    const auto mapped=at1VkBufferHostPointer(output);
    check(mapped && !std::memcmp(mapped,expected,sizeof expected),"byte ranges or layer padding");
    at1VkTextureRelease(image);
    at1VkBufferRelease(output);
    at1VkBufferRelease(data);
    std::puts("PASS byte transfers and strided R8 array");
}

void packed_asset(At1VkDevice device) {
    // An odd-width base and its 1x1 mip follow a one-byte asset header.
    alignas(std::uint32_t) std::array<std::byte,1+7*4> asset{};
    for(unsigned i=0;i<asset.size();++i)asset[i]=std::byte(3+7*i);
    auto desc=At1VkTextureDescriptor{};
    desc.size={3,2,1};
    desc.mipLevelCount=2;
    desc.format=At1VkTextureFormat_RGBA8Unorm;
    desc.usage=At1VkTextureUsage_TransferDst|At1VkTextureUsage_TransferSrc|At1VkTextureUsage_Sampled;
    auto texture=at1VkDeviceCreateTexture(device,&desc);
    check(texture,"packed texture");
    check(RgbaMips(3,2,2).upload_packed(device,texture,std::span(asset).subspan(1)),"packed upload");

    auto readback=buffer(device,32,At1VkBufferUsage_TransferDst,At1VkMemory_Readback);
    auto encoder=at1VkBeginEncoding(device);
    auto src=At1VkImageSlice{};
    src.texture=texture;
    auto dst=At1VkBufferSlice{};
    dst.buffer=readback;
    at1VkEncoderCopyTextureToBuffer(encoder,&src,&dst,&desc.size);
    const At1VkImageSize one{1,1,1};
    src.mipLevel=1;
    dst.layout.offset=24;
    at1VkEncoderCopyTextureToBuffer(encoder,&src,&dst,&one);
    auto first=finish(encoder);
    auto ticket=at1VkSubmit(device,1,&first);
    at1VkCommandBufferRelease(first);
    check(ticket,"packed readback");

    // A subimage uses a host byte offset, independent of the GPU buffer offset.
    const At1VkBufferPitch layout{5,0,0};
    check(at1VkUploadTexture(device,&src,asset.data(),9,&layout,&one),"unaligned host offset");
    encoder=at1VkBeginEncoding(device);
    dst.layout.offset=28;
    at1VkEncoderCopyTextureToBuffer(encoder,&src,&dst,&one);
    auto second=finish(encoder);
    ticket=at1VkSubmit(device,1,&second);
    at1VkCommandBufferRelease(second);
    check(ticket && at1VkDevicePoll(device,true,&ticket) && at1VkBufferInvalidate(readback,0,32),"packed submit");
    const auto data=static_cast<const std::byte *>(at1VkBufferHostPointer(readback));
    check(data && !std::memcmp(data,asset.data()+1,28) && !std::memcmp(data+28,asset.data()+5,4),
          "packed mip or offset bytes changed");
    at1VkBufferRelease(readback);
    at1VkTextureRelease(texture);
    std::puts("PASS unaligned packed RGBA8 and host offset");
}

void checkpoint_depth_words() {
    using namespace ps2::renderer::gpu;
    using Pixels=std::vector<std::uint32_t>;
    const auto round_trip=[](const Pixels &depth,std::size_t stored) {
        const Pixels color(depth.size(),0xff224466u);
        ps2::state::Writer writer;
        write_checkpoint_plane(writer,color,color.size());
        check(writer.out.size()==4+color.size()*4,"color must bound decoded depth");
        write_checkpoint_depth(writer,depth,color);
        check(writer.out.size()==8+(stored+color.size())*4,"checkpoint D32 storage");
        ps2::state::Reader input(writer.out.data(),writer.out.size());
        Pixels rgba,z;
        read_checkpoint_plane(input,rgba,color.size());
        read_checkpoint_depth(input,z,rgba);
        input.require_end();
        check(rgba==color && z==depth,"checkpoint D32 bits");
    };
    round_trip({0},1);
    round_trip(Pixels(32768,0x80000000u),1);
    round_trip(Pixels(15,0x7fc00001u),1);
    round_trip({0,0x80000000u,0},3);
    round_trip({0x7fc00001u,0x7fc00002u},2);

    const Pixels color(4),previous{123};
    for(auto count:{0u,1u,2u,3u,4u,5u}) {
        ps2::state::Writer writer;
        writer.count(count);
        Pixels words(count,42);
        writer.bytes(words.data(),words.size()*4);
        if(count==1 || count==4)writer.out.pop_back();
        ps2::state::Reader input(writer.out.data(),writer.out.size());
        Pixels restored=previous;
        bool rejected=false;
        try {read_checkpoint_depth(input,restored,color);} catch(const std::runtime_error &) {rejected=true;}
        check(rejected && restored==previous,"invalid depth replaced the previous plane");
    }
    std::puts("PASS compact uniform checkpoint depth and malformed planes");
}

void checkpoint_planes(At1VkDevice device) {
    using namespace ps2::renderer::gpu;
    constexpr std::array<std::uint32_t,6> rgba{1,2,3,4,0x80000000u,0xff332211u};
    constexpr std::array<std::uint32_t,6> depth{0,0x3e800000,0x3f000001,0x3f400000,0x3f7fffff,0x3f800000};
    auto desc=At1VkTextureDescriptor{};
    desc.size={3,2,1};
    desc.usage=At1VkTextureUsage_TransferDst|At1VkTextureUsage_TransferSrc|At1VkTextureUsage_Sampled;
    desc.format=At1VkTextureFormat_RGBA8Unorm;
    auto color=at1VkDeviceCreateTexture(device,&desc);
    desc.format=At1VkTextureFormat_D32Float;
    auto z=at1VkDeviceCreateTexture(device,&desc);
    check(color && z,"checkpoint textures");
    auto image=At1VkImageSlice{};
    image.texture=color;
    const At1VkBufferPitch layout{0,3,2};
    check(at1VkUploadTexture(device,&image,rgba.data(),sizeof rgba,&layout,&desc.size),"checkpoint color");
    auto source=buffer(device,sizeof depth,At1VkBufferUsage_TransferSrc,At1VkMemory_Upload);
    auto data=at1VkBufferHostPointer(source);
    check(data,"checkpoint depth mapping");
    std::memcpy(data,depth.data(),sizeof depth);
    check(at1VkBufferFlush(source,0,sizeof depth),"checkpoint depth flush");
    std::array planes{SurfacePlaneReadback{color,3,2,At1VkImageAspect_Auto},
                      SurfacePlaneReadback{z,3,2,At1VkImageAspect_Depth}};
    unsigned phase=0;
    const auto before=[&] {
        check(phase==0 && planes[0].staging && planes[1].staging,"checkpoint preparation order");
        phase=1;
    };
    const auto export_depth=[&](At1VkEncoder encoder) {
        check(phase==1,"checkpoint export order");phase=2;
        auto from=At1VkBufferSlice{};
        from.buffer=source;from.layout=layout;
        auto to=At1VkImageSlice{};
        to.texture=z;to.aspect=At1VkImageAspect_Depth;
        check(at1VkEncoderCopyBufferToTexture(encoder,&from,&to,&desc.size),"checkpoint depth export");
    };
    const auto submit=[&](At1VkEncoder encoder) {
        check(phase==2 && planes[0].pixels.empty() && planes[1].pixels.empty(),"premature checkpoint mapping");
        phase=3;
        auto command=at1VkEncoderFinish(encoder);
        check(command,"checkpoint finish");
        const auto ticket=at1VkSubmit(device,1,&command);
        at1VkCommandBufferRelease(command);
        return ticket && at1VkDeviceWaitSubmitted(device,ticket);
    };
    check(capture_planes(device,{},before,export_depth,submit) && phase==0,"empty checkpoint submitted work");
    check(capture_planes(device,planes,before,export_depth,submit) && phase==3,"checkpoint readback");
    at1VkBufferRelease(source);
    at1VkTextureRelease(color);
    at1VkTextureRelease(z);
    check(std::ranges::equal(planes[0].pixels,rgba) && std::ranges::equal(planes[1].pixels,depth),
          "physical color or depth changed");

    ps2::state::Writer writer;
    write_checkpoint_plane(writer,planes[0].pixels,rgba.size());
    write_checkpoint_depth(writer,planes[1].pixels,planes[0].pixels);
    ps2::state::Reader reader(writer.out.data(),writer.out.size());
    check(reader.count(0)==rgba.size(),"checkpoint texel count");
    std::array<std::uint32_t,6> first{};
    reader.bytes(first.data(),sizeof first);
    std::vector<std::uint32_t> restored;
    read_checkpoint_depth(reader,restored,first);
    reader.require_end();
    check(first==rgba && std::ranges::equal(restored,depth),"checkpoint plane layout");
    for(auto count:{rgba.size()-1,rgba.size()+1}) {
        ps2::state::Reader invalid(writer.out.data(),writer.out.size());
        bool rejected=false;
        try {read_checkpoint_plane(invalid,restored,count);} catch(const std::runtime_error &) {rejected=true;}
        check(rejected && std::ranges::equal(restored,depth),"invalid checkpoint replaced the previous plane");
    }
    std::puts("PASS checkpoint color and exact D32 planes");
}

void promotion(At1VkDevice device,unsigned af) {
    auto pixels=std::make_shared<const Words>(Words{
        0x80000000,0x80000002,0x80000008,0x8000000a,
        0x80000004,0x80000006,0x8000000c,0x8000000e});
    constexpr PixelLayout rgba{4,2,1,false};
    const Key rgb{pixels,pixels->data(),rgba};
    const Key sampled{pixels,pixels->data(),{4,2,1,false}};
    std::map<Key,At1VkBuffer> sources;
    auto base=buffer(device,sizeof(Words),At1VkBufferUsage_Storage|At1VkBufferUsage_TransferSrc,At1VkMemory_Upload);
    sources.emplace(rgb,base);
    auto mapped=at1VkBufferHostPointer(base);
    check(mapped,"map");
    std::memcpy(mapped,pixels->data(),sizeof(Words));
    check(at1VkBufferFlush(base,0,sizeof(Words)),"flush");
    check(sources.at(sampled)==base && !sources.contains({pixels,pixels->data()+1,rgba}) &&
          !sources.contains({pixels,pixels->data(),{2,4,1,false}}) &&
          !sources.contains({pixels,pixels->data(),{4,2,1,true}}) &&
          !sources.contains({std::make_shared<int>(1),pixels->data(),rgba}),"immutable slice identity");

    // One reader has been submitted. Another is held past owner release.
    auto readback=buffer(device,112,At1VkBufferUsage_TransferDst,At1VkMemory_Readback);
    const auto reader=[&](unsigned offset) {
        auto old=at1VkBeginEncoding(device);
        at1VkEncoderCopyBufferToBuffer(old,base,0,readback,offset,sizeof(Words));
        return finish(old);
    };
    auto submitted=reader(0);
    check(at1VkSubmit(device,1,&submitted)!=0,"submit RGB");
    at1VkCommandBufferRelease(submitted);
    auto before=reader(sizeof(Words));
    const unsigned levels=af ? 3 : 1;
    auto desc=At1VkTextureDescriptor{};
    desc.size={4,2,1};desc.format=At1VkTextureFormat_RGBA8Unorm;
    desc.usage=At1VkTextureUsage_TransferDst|At1VkTextureUsage_TransferSrc|At1VkTextureUsage_Sampled;
    desc.mipLevelCount=levels;
    auto texture=at1VkDeviceCreateTexture(device,&desc);
    auto sampler=create_sampler(device,0,true,af);
    check(texture && sampler,"sampled view");
    at1::vulkan::UploadStream stream(device);
    auto capture=stream.capture();
    check(!RgbaMips(2,4,levels).upload_from_buffer(device,texture,base),"transposed extent accepted");
    check(RgbaMips(4,2,levels).upload_from_buffer(device,texture,sources.at(sampled)),"promote");
    auto receipt=capture.seal();
    sources.clear();
    at1VkBufferRelease(base);
    auto cancelled=at1VkBeginEncoding(device);
    receipt.use(cancelled);
    at1VkCommandBufferRelease(finish(cancelled));
    auto next=at1VkBeginEncoding(device);
    receipt.use(next);
    unsigned offset=2*sizeof(Words);
    for(unsigned i=0;i<levels;++i) {
        auto src=At1VkImageSlice{};
        src.texture=texture;src.mipLevel=i;
        auto dst=At1VkBufferSlice{};
        const At1VkImageSize size{4u>>i,std::max(1u,2u>>i),1};
        dst.buffer=readback;dst.layout={offset,size.width,size.height};
        at1VkEncoderCopyTextureToBuffer(next,&src,&dst,&size);
        offset+=size.width*size.height*4;
    }
    const At1VkCommandBuffer commands[]{before,finish(next)};
    at1VkTextureRelease(texture);
    at1VkSamplerRelease(sampler);
    const auto ticket=at1VkSubmit(device,2,commands);
    for(auto cmd:commands)at1VkCommandBufferRelease(cmd);
    check(ticket && at1VkDevicePoll(device,true,&ticket) && at1VkBufferInvalidate(readback,0,offset),"submit");
    const auto *words=static_cast<const std::uint32_t *>(at1VkBufferHostPointer(readback));
    check(words && std::equal(pixels->begin(),pixels->end(),words) &&
          std::equal(pixels->begin(),pixels->end(),words+8) &&
          std::equal(pixels->begin(),pixels->end(),words+16),"held RGB or sampled base changed");
    if(af)check(words[24]==0x80000003 && words[25]==0x8000000b && words[26]==0x80000007,
                "promoted mip pixels");
    at1VkBufferRelease(readback);
    std::printf("PASS immutable RGB to sampled, requested AF %u, levels %u\n",af,levels);
}
}

int main(int argc,char **argv) try {
    const bool sampling=argc>1 && std::string_view(argv[argc-1])=="--sampling";
    if(sampling)--argc;
    check(argc==1 || (argc==2 && std::string_view(argv[1])=="--gpu"),"usage: ps2_immutable_image [--gpu] [--sampling]");
    auto instance_desc=At1VkInstanceDescriptor{};
    auto instance=at1VkCreateInstance(&instance_desc);
    check(instance,"instance");
    std::atomic<unsigned> errors{};
    auto desc=At1VkDeviceDescriptor{};
    desc.preference=argc==2 ? At1VkDevicePreference_HighPerformance : At1VkDevicePreference_Software;
    desc.uncapturedErrorCallbackInfo.context=&errors;
    desc.uncapturedErrorCallbackInfo.callback=[](At1VkDevice,At1VkErrorType,At1VkText message,void *context) {
        ++*static_cast<std::atomic<unsigned> *>(context);
        std::fprintf(stderr,"%.*s\n",int(message.length),message.data);
    };
    auto device=at1VkCreateDevice(instance,&desc);
    check(device,"Vulkan device");
    if(sampling)sampling_precision(device);
    byte_transfers(device);
    packed_asset(device);
    checkpoint_depth_words();
    checkpoint_planes(device);
    for(unsigned af:{0u,1u,8u})promotion(device,af);
    at1VkDeviceRelease(device);
    at1VkInstanceRelease(instance);
    check(!errors,"Vulkan error during immutable promotion");
    return 0;
} catch(const std::exception &e) {
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
