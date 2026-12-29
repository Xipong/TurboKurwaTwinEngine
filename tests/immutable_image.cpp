#include <at1/immutable_image.hpp>
#include <at1/texture_sampling.hpp>
#include <at1/vulkan_upload_stream.hpp>
#include <array>
#include <atomic>
#include <cstdio>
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
    check(argc==1 || (argc==2 && std::string_view(argv[1])=="--gpu"),"usage: ps2_immutable_image [--gpu]");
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
    for(unsigned af:{0u,1u,8u})promotion(device,af);
    at1VkDeviceRelease(device);
    at1VkInstanceRelease(instance);
    check(!errors,"Vulkan error during immutable promotion");
    return 0;
} catch(const std::exception &e) {
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
