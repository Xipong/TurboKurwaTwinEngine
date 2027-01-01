#include <at1/vulkan_scene.hpp>
#include "native_model_strips.hpp"
#include "native_model_projection.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
namespace scene = at1::vulkan_scene;
using Color = std::array<std::uint8_t,4>;
constexpr unsigned width=64, height=8;
using ps2::mesh::ModelVertex;
static_assert(sizeof(ModelVertex)==24);

void check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

template<class T>
auto own(T *value, void (*release)(T *)) {
    check(value,"Vulkan resource creation");
    return std::shared_ptr<T>(value,release);
}

auto buffer(At1VkDevice device, std::size_t bytes, At1VkBufferUsage usage, const void *input=nullptr) {
    At1VkBufferDescriptor desc{};
    desc.size=bytes;
    desc.usage=usage;
    desc.memory=input ? At1VkMemory_Upload : At1VkMemory_Readback;
    auto handle=own(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
    if (input) {
        auto *mapped=at1VkBufferHostPointer(handle.get());
        check(mapped,"upload mapping");
        std::memcpy(mapped,input,bytes);
        check(at1VkBufferFlush(handle.get(),0,bytes),"flush upload");
    }
    return handle;
}

scene::ModelTransform pose(float x) {
    scene::ModelTransform transform{};
    for (unsigned i=0;i<4;++i) transform.matrix[i][i]=1;
    transform.matrix[3][0]=x;
    transform.viewport={1,1,0,0};
    transform.depth={1,0,1,0};
    return transform;
}

void exercise(At1VkDevice device,bool adjusted,float scale=1.f) {
    scene::Painter painter;
    check(painter.init(device,scene::NearDepth::small,false,{.object_space_vertices=true}),"Painter init");
    constexpr std::array<Color,4> texels{{
        {255,0,255,255}, {192,128,80,252},
        {64,96,128,255}, {0,255,0,255},
    }};
    scene::ImageMaterial image;
    check(image.upload(painter.materials(),device,2,2,std::as_bytes(std::span(texels)),false,
                       scene::ImageMaterial::Encoding::already_premultiplied),"texture upload");

    // The outer strips use ordinary clip vertices. The inner strips sample
    // the same two texels from identical input UVs using distinct UV scales.
    std::array<scene::Vertex,12> clip{};
    std::array<ModelVertex,64> local{};
    unsigned i=0;
    for (auto index:{0,1,2,1,3,2}) {
        const float x=(index&1) ? .25f : -.25f, y=(index&2) ? -1.f : 1.f;
        clip[i]={x-.75f,y,.5f,.375f,.75f,1.5f,.5f,.25f,1};
        clip[i+6]={x+.75f,y,.5f,.75f,.375f,.5f,.75f,1,.5f};
        local[index]={x,y,.5f,.75f,.75f,192,64,32,200};
        local[index+60]={y,y,x,.75f,.75f,64,128,192,1};
        ++i;
    }
    const auto streamed=buffer(device,sizeof clip,At1VkBufferUsage_Vertex,clip.data());
    // Two sparse quads, with a restart and bit 63 set. Keep their published
    // slice through two page rollovers, then verify its actual rendered pixels.
    ps2::renderer::gpu::hw::NativeModelStrips strips;
    ps2::mesh::StripFaces topology;
    check(topology.append(4) && topology.append(56) && topology.append(4),"strip restart");
    auto a=pose(-.25f);
    if(adjusted) {
        // The same band at W=2 needs a homogeneous post-viewport shift.
        a=pose(0);
        for(unsigned i=0;i<4;++i)a.matrix[i][i]=2;
        a.depth[3]=-.25f;
    }
    // A positive homogeneous rescale must preserve CPU strip admission and
    // the same Vulkan pixels. This includes the formerly underflowing pose.
    for(auto &column:a.matrix)for(auto &entry:column)entry*=scale;
    ps2::mesh::StripFaces quad;
    check(quad.append(4),"projection quad");
    const ps2::renderer::gpu::hw::NativeModelProjection projection(std::span(local).first<4>(),a);
    const auto left_faces=projection.visible_faces(quad,-1);
    check(left_faces==12,"homogeneous CPU face admission");
    const auto faces=(topology.faces & (std::uint64_t{3}<<62)) | left_faces;
    const auto range=strips.acquire(device,local,faces,false);
    const auto &models=range.page;
    const auto first=range.first;
    strips.flush();
    check(range.bytes==8*sizeof(ModelVertex)+12*sizeof(std::uint32_t),"sparse model size");
    const auto reused=strips.acquire(device,local,faces,false);
    check(reused.page==models && reused.first==first && strips.hits==1,"reuse published strip");
    const auto before_overlap=strips.uploaded;
    const auto gap=strips.acquire(device,local,0b10100,false);
    check(gap.first>=first+12 && gap.bytes==5*sizeof(ModelVertex)+6*sizeof(std::uint32_t),
          "single shared corner");
    check(strips.uploaded-before_overlap==sizeof(ModelVertex)+6*sizeof(std::uint32_t),
          "only new vertex uploaded for partial overlap");
    strips.flush();
    const auto before_subset=strips.uploaded;
    const auto right_only=strips.acquire(device,local,std::uint64_t{3}<<62,false);
    check(right_only.page==models && strips.uploaded-before_subset==6*sizeof(std::uint32_t),
          "contained smooth strip writes indices only");
    strips.flush(); // Includes index-only publication of an already flushed vertex range.
    const auto *mapped=static_cast<const std::byte *>(at1VkBufferHostPointer(models.get()));
    const auto vertex_at=[&](unsigned index) {
        std::uint32_t vertex;
        std::memcpy(&vertex,mapped+sizeof(vertex)*index,sizeof vertex);
        ModelVertex value;
        std::memcpy(&value,mapped+sizeof(value)*vertex,sizeof value);
        return value;
    };
    for(unsigned i=0;i<6;++i) {
        const unsigned expected[]={0,1,2,2,3,4};
        const auto actual=vertex_at(gap.first+i);
        check(!std::memcmp(&actual,&local[expected[i]],sizeof actual),"partial overlap indices");
    }
    // Flat colors are per-provoking vertex, even when the source bytes match
    // a smooth draw. Keep this upload and the smooth mapping independent.
    auto colored=local;
    colored[0].r=1;colored[1].r=2;colored[2].r=3;
    const auto smooth=strips.acquire(device,colored,4,false);
    const auto before_flat=strips.uploaded;
    const auto flat=strips.acquire(device,colored,4,true);
    check(strips.uploaded-before_flat==3*sizeof(ModelVertex)+3*sizeof(std::uint32_t),"flat independent upload");
    for(unsigned i=0;i<3;++i) {
        check(vertex_at(smooth.first+i).r==colored[i].r,"smooth color retained");
        check(vertex_at(flat.first+i).r==colored[2].r,"flat provoking color");
    }
    strips.flush();
    // Two distinct sources and masks whose old hash(source) XOR rotl(mask,17)
    // is identical. Both exact ranges must stay reusable without any new writes.
    std::array<ModelVertex,64> row0{},row1{};
    for(unsigned j=0;j<64;++j) {
        row0[j].x=row1[j].x=float(j);
        row1[j].y=1;
    }
    const auto full=~std::uint64_t{3};
    constexpr std::uint64_t scattered=0x22bc40d0c958f2ecULL;
    strips.acquire(device,row0,4,false);
    strips.acquire(device,row1,4,false);
    const auto dense=strips.acquire(device,row0,full,false);
    const auto sparse=strips.acquire(device,row1,scattered,false);
    const auto writes=strips.uploaded;
    const auto again0=strips.acquire(device,row0,full,false);
    const auto again1=strips.acquire(device,row1,scattered,false);
    check(again0.page==dense.page && again0.first==dense.first &&
          again1.page==sparse.page && again1.first==sparse.first &&
          strips.uploaded==writes,"distinct source-mask pairs evicted each other");
    strips.flush();
    for (auto mask:{0u,1u,2u,8u}) {
        bool rejected=false;
        try { strips.acquire(device,std::span(local).first(3),mask,false); }
        catch (const std::invalid_argument &) { rejected=true; }
        check(rejected,"accepted invalid strip endpoints");
    }
    bool checked_previous=false;
    for (unsigned n=1;strips.pages<3 && n<=8192;++n) {
        local[0].x=float(n);
        strips.acquire(device,local,~std::uint64_t{3},true);
        if(!checked_previous && strips.pages==2) {
            // A different mask on the current page must not hide a complete
            // indexed draw on the preceding page.
            const auto elsewhere=strips.acquire(device,colored,16,false);
            const auto prior=strips.acquire(device,colored,4,true);
            check(elsewhere.page!=models && prior.page==models && prior.first==flat.first,
                  "previous-page exact flat variant hidden by current smooth source");
            checked_previous=true;
        }
    }
    strips.flush();
    check(checked_previous && strips.pages==3,"model page rollover");
    const auto before_new_page=strips.uploaded;
    const auto new_page=strips.acquire(device,colored,8,false);
    check(new_page.page!=models && strips.uploaded-before_new_page==3*sizeof(ModelVertex)+3*sizeof(std::uint32_t),
          "old page cannot supply new indices");
    strips.flush();
    // Red may exceed one. Alpha must saturate before modulating RGB.
    const scene::ModelSample left{a,{},0,1,{.5f,1,1.f/128,0,1.f/128,0}};
    // The second pose contributes to position, not to the fixed alpha.
    // The first two columns cancel before adding the quarter-unit X in
    // the third column. Reassociation would collapse this strip to a line.
    const auto cancel=[adjusted](float offset) {
        auto p=pose(adjusted ? 0 : offset);
        if(adjusted) {
            // Recover the same width after dividing both shifted endpoints.
            p.viewport[0]=.75f;
            p.depth[3]=offset*.75f;
        }
        p.matrix[0][0]=0x1p24f;p.matrix[1][0]=-0x1p24f;p.matrix[2][0]=1;
        p.matrix[2][2]=0;p.matrix[3][2]=.5f;
        return p;
    };
    const scene::ModelSample right{cancel(0),cancel(1),.25f,adjusted ? .75f : 1.f,{1,.5f,1.f/256,.25f,0,.5f}};
    At1VkLimits limits{};
    check(at1VkDeviceGetLimits(device,&limits)==At1VkStatus_Success,"device limits");
    const auto alignment=limits.minUniformBufferOffsetAlignment;
    check(alignment!=0,"uniform alignment");
    const auto stride=std::uint32_t((sizeof(left)+alignment-1)/alignment*alignment);
    std::vector<std::byte> page(stride+sizeof(right));
    std::memcpy(page.data(),&left,sizeof left);
    std::memcpy(page.data()+stride,&right,sizeof right);
    const auto uniform=buffer(device,page.size(),At1VkBufferUsage_Uniform,page.data());
    auto group=own(painter.materials().create_parameters(uniform.get(),sizeof left),at1VkDescriptorSetRelease);

    auto target=[&](At1VkTextureFormat format, At1VkTextureUsage usage) {
        At1VkTextureDescriptor desc{};
        desc.size={width,height,1};
        desc.format=format;
        desc.usage=usage;
        return own(at1VkDeviceCreateTexture(device,&desc),at1VkTextureRelease);
    };
    const auto color=target(scene::Painter::color_format,At1VkTextureUsage_ColorAttachment|At1VkTextureUsage_TransferSrc);
    const auto depth=target(scene::Painter::depth_format,At1VkTextureUsage_DepthStencilAttachment);
    const scene::Pass pass{color.get(),depth.get()};
    const auto encoder=own(at1VkBeginEncoding(device),at1VkEncoderRelease);
    std::vector<scene::Draw> draws{{image.group(),0,6}};
    for (unsigned corner=0;corner<12;corner+=3) {
        scene::Draw draw{image.group(),corner<6 ? first+corner : right_only.first+corner-6,3};
        draw.model={models,{group,corner<6 ? 0u : stride}};
        draws.push_back(draw);
    }
    draws.push_back({image.group(),6,6});
    // A clip draw followed by a new index page. Selectively discard a
    // nearer, contrasting overlay using the indexed draw's firstInstance.
    std::array<ModelVertex,4> overlay{};
    for (unsigned j=0;j<4;++j) {
        const auto &p=local[j+60];
        overlay[j]={p.z,p.y,.25f,p.u,p.v,0,255,255,1};
    }
    const auto fresh=strips.acquire(device,overlay,12,true);
    strips.flush();
    check(fresh.page!=models,"distinct model pages");
    scene::Draw mask{image.group(),fresh.first,6};
    mask.model={fresh.page,{group,0}};
    mask.policy.alpha={scene::AlphaCompare::greater,128};
    draws.push_back(mask);
    auto bad=draws[4];
    bad.first=std::uint32_t(at1VkBufferGetSize(models.get())/4)-2;
    check(!painter.encode(encoder.get(),pass,nullptr,0,{bad}),"accepted out-of-range model");
    bad.first=UINT32_MAX;
    check(!painter.encode(encoder.get(),pass,nullptr,0,{bad}),"accepted index overflow");
    bad.first=0;
    bad.model.vertices=streamed;
    check(!painter.encode(encoder.get(),pass,nullptr,0,{bad}),"accepted missing index usage");

    std::uint64_t calls=0;
    at1::vulkan_draw_calls::current=&calls;
    const bool encoded=painter.encode(encoder.get(),pass,streamed.get(),clip.size(),draws);
    at1::vulkan_draw_calls::current=nullptr;
    check(encoded,"mixed clip and model draws");
    check(calls==5,"merge adjacent triangles only within a pose");

    // The model uniform is read only through its dynamic descriptor. Each
    // recording protects its bytes independently of the cached group.
    const auto writer=own(at1VkBeginEncoding(device),at1VkEncoderRelease);
    const auto reserve=[&] { return at1VkEncoderReserveUpload(writer.get(),uniform.get(),page.size()); };
    check(!reserve(),"uniform writable during descriptor read");

    constexpr auto bytes=width*height*sizeof(Color);
    const auto output=buffer(device,bytes,At1VkBufferUsage_TransferDst);
    At1VkImageSlice src{};
    src.texture=color.get();
    At1VkBufferSlice dst{};
    dst.buffer=output.get();
    dst.layout={0,width,height};
    constexpr At1VkImageSize extent{width,height,1};
    at1VkEncoderCopyTextureToBuffer(encoder.get(),&src,&dst,&extent);
    const auto command=own(at1VkEncoderFinish(encoder.get()),at1VkCommandBufferRelease);
    {
        const auto replay=own(at1VkBeginDeferredEncoding(device),at1VkEncoderRelease);
        check(painter.encode(replay.get(),pass,streamed.get(),clip.size(),draws),"deferred descriptor read");
    }
    check(!reserve(),"cancelling replay exposed a recorded uniform");
    const auto recorded=command.get();
    const auto ticket=at1VkSubmit(device,1,&recorded);
    check(ticket && at1VkDevicePoll(device,true,&ticket),"render completion");
    check(reserve(),"cached descriptor blocked reuse after render completion");
    check(at1VkBufferInvalidate(output.get(),0,bytes),"readback visibility");
    const auto *pixels=static_cast<const Color *>(at1VkBufferHostPointer(output.get()));
    check(pixels,"readback mapping");
    for (unsigned y=0;y<height;++y) for (unsigned x=0;x<width;++x) {
        const Color expected=x<width/2 ? Color{96,48,32,255} : Color{48,48,40,126};
        const auto &actual=pixels[y*width+x];
        if (actual!=expected) {
            std::fprintf(stderr,"pixel (%u,%u) got %u,%u,%u,%u expected %u,%u,%u,%u\n",x,y,
                         actual[0],actual[1],actual[2],actual[3],expected[0],expected[1],expected[2],expected[3]);
            throw std::runtime_error("model and clip vertex output");
        }
    }
}
} // namespace

int main(int argc,char **argv) try {
    check(argc==1 || (argc==2 && std::string_view(argv[1])=="--gpu"),"usage: ps2_model_vertex [--gpu]");
    std::atomic<unsigned> errors{};
    At1VkInstanceDescriptor instance_desc{};
    const auto instance=own(at1VkCreateInstance(&instance_desc),at1VkInstanceRelease);
    At1VkDeviceDescriptor desc{};
    desc.preference=argc==2 ? At1VkDevicePreference_HighPerformance : At1VkDevicePreference_Software;
    desc.uncapturedErrorCallbackInfo.context=&errors;
    desc.uncapturedErrorCallbackInfo.callback=[](At1VkDevice,At1VkErrorType,At1VkText text,void *context) {
        ++*static_cast<std::atomic<unsigned> *>(context);
        std::fprintf(stderr,"%.*s\n",int(text.length),text.data);
    };
    auto device=own(at1VkCreateDevice(instance.get(),&desc),at1VkDeviceRelease);
    exercise(device.get(),false);
    exercise(device.get(),true);
    exercise(device.get(),true,0x1p-60f);
    device.reset();
    check(!errors,"Vulkan errors");
    std::puts("PASS model projection, UV, tint, alpha and adjacent pose ranges");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr,"%s\n",error.what());
    return 1;
}
