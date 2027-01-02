#include "scene_buffers.hpp"
#include "ps2/indirect_readback.hpp"
#include <cassert>
#include <array>

struct At1VkEncoderImpl {} encoder;
struct At1VkCommandBufferImpl {} command;
struct At1VkBufferImpl { std::array<unsigned,32> data; };
static unsigned count=0;
static bool refuse=false;
static At1VkSubmissionCallbackInfo pending;
At1VkBuffer at1VkDeviceCreateBuffer(At1VkDevice,const At1VkBufferDescriptor *desc) {
    if(refuse || desc->size>128)return nullptr;
    auto buffer=new At1VkBufferImpl;
    buffer->data.fill(~0u);
    ++count;
    return buffer;
}
void at1VkBufferRelease(At1VkBuffer b) {if(b){--count;delete b;}}
void *at1VkBufferHostPointer(At1VkBuffer b){return b->data.data();}
At1VkBool at1VkBufferFlush(At1VkBuffer,std::uint64_t,std::uint64_t size) {return size==16;}
At1VkBool at1VkBufferInvalidate(At1VkBuffer,std::uint64_t,std::uint64_t) {return true;}
void at1VkEncoderCopyBufferToBuffer(At1VkEncoder,At1VkBuffer src,std::uint64_t x,
                                At1VkBuffer dst,std::uint64_t y,std::uint64_t n) {
    std::memcpy(reinterpret_cast<char *>(dst->data.data())+y,
                reinterpret_cast<const char *>(src->data.data())+x,n);
}
void at1VkOnSubmissionComplete(At1VkDevice,At1VkSubmissionIndex,At1VkSubmissionCallbackInfo cb) {pending=cb;}
struct Stats : std::enable_shared_from_this<Stats> {
    bool incomplete{},discarded{};
    unsigned submissions{},indirect_draws{},indirect_visible{},reported{};
    void bucket(unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,const char *visible) {
        assert(!std::strcmp(visible,"1,2"));++reported;
    }
};
int main() {
    using namespace ps2::renderer::gpu;
    At1VkBuffer buffer{}; std::uint64_t capacity{};
    auto create=[](std::uint64_t n,At1VkBufferUsage use){return scene_buffer(nullptr,n,use);};
    assert(grow_scene_buffer(buffer,capacity,24,At1VkBufferUsage_Vertex,16,create));
    auto previous=buffer;
    assert(!grow_scene_buffer(buffer,capacity,24,At1VkBufferUsage_Vertex,16,create));
    refuse=true;
    try {grow_scene_buffer(buffer,capacity,25,At1VkBufferUsage_Vertex,16,create);return 1;}
    catch(const std::runtime_error &) {}
    assert(buffer==previous && capacity==24);
    refuse=false;
    assert(grow_scene_buffer(buffer,capacity,25,At1VkBufferUsage_Vertex,16,create));
    assert(capacity==48 && count==1);
    const std::uint32_t x=42;
    auto mapped=resident_scene_buffer(nullptr,std::as_bytes(std::span(&x,1)),At1VkBufferUsage_Storage,{});
    assert(mapped->data[0]==42 && mapped->data[1]==0 && mapped->data[3]==0);
    mapped.reset();
    using Trace=ps2::IndirectReadback<Stats>;
    Trace trace;
    auto stats=std::make_shared<Stats>();
    buffer->data={1,2,1,0,0,1,2};
    Trace::BucketRange range{1,3,0,16};
    trace.watch(&encoder,*stats);
    trace.capture(*stats,true,nullptr,&encoder,buffer,{&range,1},1);
    trace.finished(&encoder,&command);
    At1VkCommandBuffer cmd=&command;
    trace.submit(nullptr,1,{&cmd,1});
    assert(stats->submissions==1 && !stats->reported && count==2);
    pending.callback(At1VkSubmissionStatus_Success,{},pending.context);
    assert(count==1 && stats->indirect_draws==1 && stats->indirect_visible==2 && stats->reported==1);
    trace.capture(*stats,false,nullptr,&encoder,buffer,{&range,1},2);
    trace.discard(&encoder);
    assert(count==1 && stats->discarded && !stats->incomplete);
    at1VkBufferRelease(buffer);
}
