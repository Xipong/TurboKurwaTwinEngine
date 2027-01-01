#include "native_recording_upload.hpp"
#include "native_resident_geometry.hpp"
#include "surface_resize.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
using namespace ps2::renderer::gpu::hw;
using Word=std::uint32_t;
using Output=std::array<Word,6>;

void check(bool ok,const char *why) {
    if(!ok)throw std::runtime_error(why);
}
template<class T> auto own(T *value,void (*release)(T *)) {
    check(value,"Vulkan resource creation");
    return std::unique_ptr<T,void (*)(T *)>(value,release);
}
auto begin(At1VkDevice device) {
    return own(at1VkBeginDeferredEncoding(device),at1VkEncoderRelease);
}

void vertices(At1VkDevice device) {
    NativeVertexPages<Word,1> pages;
    const std::array<Word,3> input{2,3,5};
    auto a=begin(device),b=begin(device);
    check(!pages.write(device,a.get(),{}),"empty stream");
    auto held=pages.write(device,a.get(),input);
    const auto first=held.get();
    a.reset();
    check(pages.write(device,b.get(),input).get()!=first,"retained CPU reader overwritten");
    held.reset();
    check(pages.write(device,b.get(),input).get()==first,"available page was not reused");
    auto c=begin(device);
    check(pages.write(device,c.get(),input).get()!=first,"pending encoder reservation overwritten");
    b.reset();
    check(pages.write(device,c.get(),input).get()==first,"cancelled page was not released");
    check(pages.uploads==5 && pages.allocations==3,"unexpected vertex page growth");
}


void capacity_matching(At1VkDevice device) {
    // Build the cache in descending size order. The small request must not
    // monopolize the only page capable of satisfying the later large one.
    std::array<NativeUploadBuffer,2> cache;
    constexpr auto usage=At1VkBufferUsage_Vertex|At1VkBufferUsage_TransferSrc;
    const auto write=[&](At1VkEncoder enc,std::span<const Word> data) {
        auto page=NativeRecordingUpload::reserve(device,enc,usage,cache,data.size_bytes(),"capacity matching");
        std::memcpy(page.mapped,data.data(),data.size_bytes());
        check(page.seal(enc,data.size_bytes()),"seal capacity match");
        return page;
    };
    const std::array<Word,4> old_small{1,1,1,1}, small{7,11,13,17};
    std::array<Word,64> old_large{},large{};
    for(unsigned i=0;i<large.size();++i)large[i]=100+i;
    auto warm=begin(device);
    auto big_page=write(warm.get(),old_large);
    auto small_page=write(warm.get(),old_small);
    check(big_page.allocated && small_page.allocated && big_page.slot==0 && small_page.slot==1,
          "capacity fixture uses two distinct pages");
    const auto big=big_page.buffer.get(), little=small_page.buffer.get();
    big_page={};small_page={};warm.reset();

    auto reader=begin(device);
    auto a=write(reader.get(),small);
    auto b=write(reader.get(),large);
    check(!a.allocated && !b.allocated && a.buffer.get()==little && b.buffer.get()==big,
          "smallest-fit matching allocated an extra page");

    // The verified allocation count is tied to actual GPU reads, not just
    // to the host's decision. Warm contents differ from both new uploads.
    At1VkBufferDescriptor desc{};
    desc.size=sizeof(small)+sizeof(large);
    desc.memory=At1VkMemory_Readback;desc.usage=At1VkBufferUsage_TransferDst;
    auto dst=own(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
    at1VkEncoderCopyBufferToBuffer(reader.get(),a.buffer.get(),0,dst.get(),0,sizeof(small));
    at1VkEncoderCopyBufferToBuffer(reader.get(),b.buffer.get(),0,dst.get(),sizeof(small),sizeof(large));
    auto command=own(at1VkEncoderFinish(reader.get()),at1VkCommandBufferRelease);
    const auto recorded=command.get();
    const auto fence=at1VkSubmit(device,1,&recorded);
    check(fence && at1VkDevicePoll(device,true,&fence),"capacity match submission");
    check(at1VkBufferInvalidate(dst.get(),0,desc.size),"capacity match readback visibility");
    const auto *pixels=static_cast<const std::byte *>(at1VkBufferHostPointer(dst.get()));
    check(pixels && !std::memcmp(pixels,small.data(),sizeof(small)) &&
          !std::memcmp(pixels+sizeof(small),large.data(),sizeof(large)),"capacity match GPU bytes");

    // The best-sized page may be unavailable to a later recording even
    // after its CPU owner leaves. Try the next page, not a third allocation.
    a={};b={};command.reset();reader.reset();
    auto pending=begin(device);
    auto held=write(pending.get(),small);
    check(held.buffer.get()==little && !held.allocated,"small page was not reused after completion");
    held={};
    auto next=begin(device);
    auto fallback=write(next.get(),small);
    check(fallback.buffer.get()==big && !fallback.allocated,"pending exact-size page was not skipped");
    std::puts("PASS capacity matching: two pages for two warm and two live uploads");
}

// A plane may be constant independently of its two companions. Check the
// actual staging handles held by the encoder, then read all three GPU images.
void plane_restores(At1VkDevice device) {
    constexpr unsigned width=6,height=4,n=width*height,rw=3,rh=2,m=rw*rh;
    SurfaceResize resize;
    resize.prepare(device);
    const auto image=[&](At1VkTextureFormat format,At1VkTextureUsage attachment) {
        At1VkTextureDescriptor desc{};
        desc.size={width,height,1};desc.format=format;
        desc.usage=attachment|At1VkTextureUsage_TransferSrc|At1VkTextureUsage_TransferDst;
        return own(at1VkDeviceCreateTexture(device,&desc),at1VkTextureRelease);
    };
    auto color=image(At1VkTextureFormat_RGBA8Unorm,At1VkTextureUsage_ColorAttachment);
    auto raw=image(At1VkTextureFormat_R32Uint,At1VkTextureUsage_ColorAttachment);
    auto z=image(At1VkTextureFormat_D32Float,At1VkTextureUsage_DepthStencilAttachment);
    const SurfaceResize::Attachments attachments{color.get(),raw.get(),z.get()};
    At1VkBufferDescriptor bd{};
    bd.size=3*n*sizeof(Word);bd.memory=At1VkMemory_Readback;bd.usage=At1VkBufferUsage_TransferDst;
    auto readback=own(at1VkDeviceCreateBuffer(device,&bd),at1VkBufferRelease);
    auto buffers=[&]{At1VkResourceCounts c{};at1VkGetResourceCounts(device,&c);return c.buffers;};
    std::array<Word,n> seed_color{},seed_raw{},seed_z{};
    for(unsigned i=0;i<n;++i) {
        seed_color[i]=0x78563412u+i;seed_raw[i]=0xebcd1234u+i;seed_z[i]=0x3e000000u+i;
    }
    for(unsigned scenario=0;scenario<9;++scenario) {
        const auto mask=std::min(scenario,7u);
        auto enc=begin(device);
        resize.restore(device,enc.get(),attachments,width,height,seed_color,seed_raw,seed_z);
        std::array<Word,m> c{},r{},d{},mapped{};
        for(unsigned i=0;i<m;++i) {
            c[i]=0xa07031e5u+((mask&1)?0:i);r[i]=0xfee52171u+((mask&2)?0:i);
            d[i]=0x3f000000u+i;mapped[i]=d[i];
            if(mask&4) {
                // Both endpoint preimages differ in bits, not in restored D32.
                constexpr Word zero[]{0x80000000u,0xff800000u,0x7fc01234u};
                constexpr Word one[]{0x3f800000u,0x3f800001u,0x7f800000u};
                d[i]=(mask&2)?one[i%3]:zero[i%3];mapped[i]=(mask&2)?one[0]:0;
                if(scenario==8)d[i]=mapped[i]=0x3f000000u; // bitwise uniform interior depth
            }
        }
        const auto initial=buffers();
        resize.restore(device,enc.get(),attachments,rw,rh,c,r,d);
        check(buffers()==initial+3-std::popcount(mask),"mixed restore staged a constant plane");
        const At1VkImageSize extent{width,height,1};
        const std::array images{color.get(),raw.get(),z.get()};
        for(unsigned plane=0;plane<3;++plane) {
            At1VkImageSlice src{};src.texture=images[plane];
            if(plane==2)src.aspect=At1VkImageAspect_Depth;
            At1VkBufferSlice dst{};dst.buffer=readback.get();dst.layout.offset=plane*n*sizeof(Word);
            at1VkEncoderCopyTextureToBuffer(enc.get(),&src,&dst,&extent);
        }
        auto command=own(at1VkEncoderFinish(enc.get()),at1VkCommandBufferRelease);
        const auto recorded=command.get();const auto ticket=at1VkSubmit(device,1,&recorded);
        check(ticket && at1VkDevicePoll(device,true,&ticket) &&
              at1VkBufferInvalidate(readback.get(),0,bd.size),"mixed restore submission");
        const auto *pixels=static_cast<const Word *>(at1VkBufferHostPointer(readback.get()));
        check(pixels,"map restore readback");
        for(unsigned i=0;i<n;++i) {
            const unsigned x=i%width,y=i/width,j=y*rw+x;
            const bool inside=x<rw && y<rh;
            check(pixels[i]==(inside?c[j]:seed_color[i]) && pixels[n+i]==(inside?r[j]:seed_raw[i]) &&
                  pixels[2*n+i]==(inside?mapped[j]:seed_z[i]),"mixed restore missed or over-cleared texels");
        }
    }
    // An RGBA image with no attachment usage still supports a transfer restore.
    auto transfer=image(At1VkTextureFormat_RGBA8Unorm,At1VkTextureUsage_Sampled);
    auto enc=begin(device);
    seed_color.fill(0x73625140u);
    const auto initial=buffers();
    resize.restore(device,enc.get(),{transfer.get()},width,height,seed_color,{},{});
    check(buffers()==initial+1,"transfer-only restore lost its copy fallback");
}
void exercise(At1VkDevice device) {
    constexpr At1VkBufferUsage usage=At1VkBufferUsage_Vertex|At1VkBufferUsage_TransferSrc;
    std::array<NativeUploadBuffer,1> cache;
    std::array<NativeUploadSlab::Publication,1> publications{};
    NativeUploadSlab::Receipt stale;
    {
        auto abandoned=begin(device);
        NativeUploadSlab slab(device,abandoned.get(),usage,cache,"cancelled",publications);
        const auto first=slab.append(Word{1});
        stale=slab.receipt(first);
        check(slab.reuse(stale).buffer==first.buffer && !publications[0].bytes,"premature publication");
    }
    auto reader=begin(device);
    NativeUploadSlab slab(device,reader.get(),usage,cache,"live",publications);
    bool rejected=false;
    try {
        slab.append(8,4,[](auto *){});
    } catch(const std::logic_error &) { rejected=true; }
    check(rejected && !slab.slices() && !publications[0].bytes,"invalid binding changed state");
    const auto first=slab.append(Word{11});
    check(first.buffer==cache[0].get() && !slab.reuse(stale).buffer,"stale generation survived reuse");
    const auto second=slab.append(Word{13});
    check(first.buffer==second.buffer && second.offset>=4,"overlapping payloads");
    // The full descriptor range will not fit after two appends. A spill
    // must preserve both the prefix and its publication in the cached slot.
    const auto third=slab.append(4,at1VkBufferGetSize(first.buffer),[](auto *dst) {
        const Word value=17;
        std::memcpy(dst,&value,4);
    });
    check(!slab.cached() && third.buffer!=first.buffer && !third.offset,"binding range rollover");
    check(publications[0].bytes==second.offset+4 && slab.finish() && slab.payload_bytes()==12,
          "incorrect published prefix");

    NativeResidentGeometry pages("resident",At1VkBufferUsage_TransferSrc);
    const auto one=pages.reserve(device,1);
    one.words[0]=19;
    const auto two=pages.reserve(device,1);
    two.words[0]=23;
    check(one.initialization==two.initialization && two.first_word==1,"suffix batching");
    const auto count=at1VkBufferGetSize(one.storage.get())/sizeof(Word);
    NativeResidentGeometry::Reservation next;
    {
        auto cancelled=begin(device);
        auto scope=pages.read(cancelled.get());
        pages.use(one.initialization,cancelled.get());
        {
            auto nested=pages.read(cancelled.get());
            pages.use(two.initialization,cancelled.get());
            nested.finish();
        }
        next=pages.reserve(device,count);
        std::ranges::fill(next.words,29u);
        check(one.storage!=next.storage && next.first_word==0,"geometry page rollover");
        pages.use(next.initialization,cancelled.get());
        scope.finish();
    }
    {
        auto reads=pages.read(reader.get());
        pages.use(one.initialization,reader.get());
        pages.use(two.initialization,reader.get());
        pages.use(next.initialization,reader.get());
        reads.finish();
    }
    At1VkBufferDescriptor desc{};
    desc.size=sizeof(Output);desc.memory=At1VkMemory_Readback;desc.usage=At1VkBufferUsage_TransferDst;
    const auto dst=own(at1VkDeviceCreateBuffer(device,&desc),at1VkBufferRelease);
    const auto copy=[&](unsigned index,At1VkBuffer buffer,std::uint64_t offset) {
        at1VkEncoderCopyBufferToBuffer(reader.get(),buffer,offset,dst.get(),index*sizeof(Word),sizeof(Word));
    };
    copy(0,first.buffer,first.offset);
    copy(1,second.buffer,second.offset);
    copy(2,third.buffer,third.offset);
    copy(3,one.storage.get(),0);
    copy(4,two.storage.get(),sizeof(Word));
    copy(5,next.storage.get(),(count-1)*sizeof(Word));
    pages.reset();
    const auto command=own(at1VkEncoderFinish(reader.get()),at1VkCommandBufferRelease);
    const auto recorded=command.get();
    const auto fence=at1VkSubmit(device,1,&recorded);
    check(fence && at1VkDevicePoll(device,true,&fence),"submission failed");
    check(at1VkBufferInvalidate(dst.get(),0,sizeof(Output)),"readback visibility");
    const Output expected{11,13,17,19,23,29};
    const auto *actual=at1VkBufferHostPointer(dst.get());
    check(actual && !std::memcmp(actual,expected.data(),sizeof(expected)),"incorrect GPU output");

    // A replay can outlive both its original upload and the selected CPU
    // scene. Each recorded reader keeps the page immutable independently.
    auto replay=begin(device),other=begin(device),writer=begin(device);
    const auto replay_copy=[&](At1VkEncoder enc) {
        at1VkEncoderCopyBufferToBuffer(enc,first.buffer,first.offset,dst.get(),sizeof(Word),sizeof(Word));
    };
    replay_copy(replay.get());
    replay_copy(other.get());
    const auto pending=own(at1VkEncoderFinish(replay.get()),at1VkCommandBufferRelease);
    const auto reserve=[&] { return at1VkEncoderReserveUpload(writer.get(),first.buffer,sizeof(Word)); };
    check(!reserve(),"page exposed while recorded readers exist");
    other.reset();
    check(!reserve(),"cancelling one replay exposed another replay's page");
    const auto replay_list=pending.get();
    const auto done=at1VkSubmit(device,1,&replay_list);
    check(done && at1VkDevicePoll(device,true,&done),"replay submission failed");
    check(at1VkBufferInvalidate(dst.get(),0,sizeof(Output)),"replay readback visibility");
    check(static_cast<const Word *>(at1VkBufferHostPointer(dst.get()))[1]==11,"stale replay vertex data");
    check(reserve(),"completed replay did not release its upload page");
}
} // namespace

int main(int argc,char **argv) try {
    check(argc==1 || (argc==2 && std::string_view(argv[1])=="--gpu"),"usage: ps2_recording_upload [--gpu]");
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
    vertices(device.get());
    capacity_matching(device.get());
    plane_restores(device.get());
    exercise(device.get());
    device.reset();
    check(!errors,"Vulkan errors");
    std::puts("PASS recording upload, retained vertices and resident geometry");
    return 0;
} catch(const std::exception &error) {
    std::fprintf(stderr,"%s\n",error.what());
    return 1;
}
