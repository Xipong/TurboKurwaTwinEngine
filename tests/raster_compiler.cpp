// Exercise the real startup scheduler with a deterministic Vulkan boundary.
#include "raster_compiler.hpp"
#include <array>
#include <cassert>
#include <cstdlib>
#include <string_view>

namespace gpu=ps2::renderer::gpu;
namespace compiler=gpu::raster_compiler;

struct At1VkDeviceImpl {} device;
struct At1VkDescriptorSetLayoutImpl {} sets[2];
struct At1VkPipelineLayoutImpl {} layout;
struct At1VkShaderModuleImpl {} modules[2];
struct At1VkRenderPipelineImpl {} pipelines[8];

namespace {
using Program=compiler::Program<unsigned>;
std::atomic_uint calls{},released{};
std::array<unsigned,8> order{};
int refuse=-1;
std::thread::id owner;
std::atomic_bool worker_entered{},utilities_done{},worker_finished{};
bool overlap{};

void await(const std::atomic_bool &ready) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!ready.load()) {
        if(std::chrono::steady_clock::now()>=deadline)std::abort();
        std::this_thread::yield();
    }
}

At1VkRenderPipeline create(At1VkDevice d,const At1VkRenderPipelineDescriptor *desc,bool optional) {
    assert(d==&device && desc->nativeRaster && desc->layout==&layout);
    const auto &fragment=*desc->fragment;
    assert(fragment.targetCount==1 && fragment.targets[0].format==At1VkTextureFormat_RGBA8Unorm);
    assert(desc->depthStencil->format==At1VkTextureFormat_D32Float);
    assert(desc->vertex.bufferCount==2 && desc->vertex.buffers[1].attributeCount==1);
    assert(std::string_view(desc->vertex.entryPoint.data,desc->vertex.entryPoint.length)=="main");
    const auto id=desc->vertex.buffers[1].attributes[0].shaderLocation;
    assert(id<8 && desc->label.length==1 && desc->label.data[0]=='0'+int(id));
    assert(optional==(id==4));
    order.at(calls++)=id;
    if(overlap && !worker_entered.exchange(true)) {
        assert(std::this_thread::get_id()!=owner);
        await(utilities_done);
        worker_finished=true;
    }
    return int(id)==refuse ? nullptr : &pipelines[id];
}

std::vector<Program> roster() {
    std::vector<Program> programs;
    constexpr std::array names{'a','a','b','a','c','b','a'};
    for(unsigned i=0;i<names.size();++i) {
        At1VkVertexAttribute attr{At1VkTextureFormat_R32Uint,0,i};
        At1VkVertexBufferLayout streams[2]{};
        streams[1]={At1VkVertexStepMode_Instance,4,1,&attr};
        At1VkColorTargetState color{At1VkTextureFormat_RGBA8Unorm};
        At1VkDepthStencilState depth{At1VkTextureFormat_D32Float};
        // Counted strings and all nested arrays die before the compiler starts.
        char name=names[i],label=char('0'+i);
        char vertex[]="main";
        At1VkFragmentState fragment{&modules[i==6],{&name,1},1,&color};
        At1VkRenderPipelineDescriptor desc{};
        desc.layout=&layout;desc.vertex={&modules[0],at1VkText(vertex),2,streams};
        desc.fragment=&fragment;desc.depthStencil=&depth;desc.label={&label,1};
        programs.emplace_back(i,desc,i==4);
    }
    return programs;
}
} // namespace

extern "C" At1VkPipelineLayout at1VkDeviceCreatePipelineLayout(At1VkDevice d,const At1VkPipelineLayoutDescriptor *desc) {
    assert(d==&device && desc->pushConstantBytes==AT1_VK_RASTER_PARAMETER_WORDS*sizeof(std::uint32_t));
    assert(desc->descriptorSetLayoutCount==2 && desc->descriptorSetLayouts[0]==&sets[1] && desc->descriptorSetLayouts[1]==&sets[0]);
    return &layout;
}
extern "C" At1VkRenderPipeline at1VkDeviceCreateRenderPipeline(At1VkDevice d,const At1VkRenderPipelineDescriptor *desc) {
    return create(d,desc,false);
}
extern "C" At1VkRenderPipeline at1VkDeviceTryCreateRenderPipeline(At1VkDevice d,const At1VkRenderPipelineDescriptor *desc) {
    return create(d,desc,true);
}
extern "C" void at1VkRenderPipelineRelease(At1VkRenderPipeline pipeline) {
    assert(pipeline);
    ++released;
}

int main() {
    constexpr std::array expected{1u,1u,2u,3u,4u,4u,5u,6u,7u,8u};
    for(unsigned i=0;i<expected.size();++i)assert(compiler::automatic_lanes(i)==expected[i]);
    for(unsigned i:{12u,16u,128u})assert(compiler::automatic_lanes(i)==8);
    struct Context { At1VkDevice device; } ctx{&device};
    assert(gpu::make_raster_layout(ctx,{&sets[1],&sets[0]})==&layout);
    owner=std::this_thread::get_id();
    auto programs=roster();
    refuse=4;
    const auto result=compiler::compile(&device,programs,[]{assert(!calls);return true;},1);
    assert(result && result->lanes==1 && result->programs==7 && calls==7 && !released);
    assert(result->driver_call_sum_ms>=result->driver_call_max_ms && result->ms>=result->utility_ms);
    // Same name in a different module (6) starts an independent family.
    assert((order==std::array<unsigned,8>{0,2,4,6,1,5,3,0}));
    for(const auto &program:programs) {
        assert(!program.source && program.pipeline==(program.key==4 ? nullptr : &pipelines[program.key]));
        if(program.pipeline)at1VkRenderPipelineRelease(program.pipeline);
    }
    assert(!compiler::compile(&device,programs,[]{assert(false);return true;}));
    programs=roster();
    calls=released=0;
    refuse=0;
    bool failed=false;
    try {(void)compiler::compile(&device,programs,[]{return true;},2);}
    catch(const std::runtime_error &) {failed=true;}
    assert(failed && calls==7 && released==6);
    for(const auto &program:programs)assert(!program.pipeline && program.source);

    refuse=-1;overlap=true;
    for(bool throws:{false,true}) {
        calls=released=0;
        worker_entered=utilities_done=worker_finished=false;
        bool caught=false;
        try {
            const auto stats=compiler::compile(&device,programs,[&] {
                assert(std::this_thread::get_id()==owner);
                await(worker_entered);
                utilities_done=true;
                if(throws)throw std::logic_error("utilities");
                return false;
            },2);
            assert(!stats);
        } catch(const std::logic_error &) {caught=true;}
        assert(caught==throws && worker_finished && calls==7 && released==7);
        for(const auto &program:programs)assert(!program.pipeline && program.source);
    }
    overlap=false;calls=0;
    const auto retry=compiler::compile(&device,programs,[]{return true;});
    assert(retry && retry->lanes>=1 && retry->lanes<=programs.size() && calls==7);
    for(const auto &program:programs) {
        assert(program.pipeline==&pipelines[program.key] && !program.source);
        at1VkRenderPipelineRelease(program.pipeline);
    }
}
