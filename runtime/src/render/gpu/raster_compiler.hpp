#pragma once

#include <at1/vulkan.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace ps2::renderer::gpu {

// Native raster programs and their companion passes share the parameter ABI.
inline At1VkPipelineLayout make_raster_layout(const auto &context,
        std::initializer_list<At1VkDescriptorSetLayout> groups) {
    At1VkPipelineLayoutDescriptor desc{};
    desc.pushConstantBytes=AT1_VK_RASTER_PARAMETER_WORDS*sizeof(std::uint32_t);
    desc.descriptorSetLayoutCount=groups.size();
    desc.descriptorSetLayouts=groups.begin();
    return at1VkDeviceCreatePipelineLayout(context.device,&desc);
}

namespace raster_compiler {

// The caller participates. Leave a CPU for other startup work above four CPUs.
constexpr unsigned automatic_lanes(unsigned hardware) {
    hardware=std::max(1u,hardware);
    return std::min(hardware,std::clamp(hardware-1,4u,8u));
}
inline constexpr unsigned max_lanes=16;

// Only the device, shader modules and layouts are borrowed through the join.
// A source has a fixed address even when the owner grows its program vector.
class Source {
    At1VkRenderPipelineDescriptor descriptor_;
    At1VkFragmentState fragment_{};
    At1VkDepthStencilState depth_{};
    std::string vertex_entry_,fragment_entry_,label_;
    std::vector<At1VkColorTargetState> colors_;
    std::vector<At1VkVertexBufferLayout> streams_;
    std::vector<std::vector<At1VkVertexAttribute>> attributes_;
    bool optional_;

    static void retain(At1VkText &text,std::string &storage) {
        if(!text.data)return;
        storage.assign(text.data,text.length);
        text.data=storage.data();
    }
    template<class T> static void retain(const T *&data,std::size_t count,std::vector<T> &storage) {
        if(count)storage.assign(data,data+count);
        data=storage.data();
    }
public:
    Source(const At1VkRenderPipelineDescriptor &desc,bool optional)
        : descriptor_(desc),attributes_(desc.vertex.bufferCount),optional_(optional) {
        descriptor_.nativeRaster=true;
        retain(descriptor_.label,label_);
        auto &vertex=descriptor_.vertex;
        retain(vertex.entryPoint,vertex_entry_);
        retain(vertex.buffers,vertex.bufferCount,streams_);
        for(std::size_t i=0;i<streams_.size();++i)
            retain(streams_[i].attributes,streams_[i].attributeCount,attributes_[i]);
        if(desc.fragment) {
            fragment_=*desc.fragment;
            retain(fragment_.entryPoint,fragment_entry_);
            retain(fragment_.targets,fragment_.targetCount,colors_);
            descriptor_.fragment=&fragment_;
        }
        if(desc.depthStencil) {
            depth_=*desc.depthStencil;
            descriptor_.depthStencil=&depth_;
        }
    }
    Source(const Source &)=delete;
    Source &operator=(const Source &)=delete;
    bool same_family(const Source &other) const {
        return fragment_.module==other.fragment_.module && fragment_entry_==other.fragment_entry_;
    }
    bool optional() const {return optional_;}
    At1VkRenderPipeline create(At1VkDevice device) const {
        return optional_ ? at1VkDeviceTryCreateRenderPipeline(device,&descriptor_)
                         : at1VkDeviceCreateRenderPipeline(device,&descriptor_);
    }
};

// The owner defines signature equality and owns each published pipeline.
template<class Key> struct Program {
    Key key;
    At1VkRenderPipeline pipeline{};
    std::unique_ptr<const Source> source;
    Program(Key signature,const At1VkRenderPipelineDescriptor &desc,bool optional)
        : key(std::move(signature)),source(std::make_unique<Source>(desc,optional)) {}
};

// Adjacent variants often wait on the same driver library. Start one from
// each fragment family before returning to siblings, in first-seen order.
template<class Key> auto compile_order(std::vector<Program<Key>> &programs) {
    std::vector<std::vector<Program<Key> *>> families;
    std::size_t rounds=0;
    for(auto &program:programs)if(program.source) {
        const auto family=std::ranges::find_if(families,[&](const auto &group) {
            return group.front()->source->same_family(*program.source);
        });
        auto &group=family==families.end() ? families.emplace_back() : *family;
        group.push_back(&program);
        rounds=std::max(rounds,group.size());
    }
    std::vector<Program<Key> *> jobs;
    jobs.reserve(programs.size());
    for(std::size_t round=0;round<rounds;++round)
        for(auto &family:families)
            if(round<family.size())jobs.push_back(family[round]);
    return jobs;
}

struct Timings {
    std::size_t programs{},lanes{1};
    double ms{},driver_call_sum_ms{},driver_call_max_ms{},utility_ms{};
};

// No batch is published on utility failure, an exception or a required
// program refusal. The owner must not mutate the roster during preparation.
template<class Key,class Prepare>
std::optional<Timings> compile(At1VkDevice device,std::vector<Program<Key>> &programs,
                              Prepare prepare,unsigned requested=0) {
    const auto jobs=compile_order(programs);
    if(jobs.empty())return std::nullopt;
    if(!requested)requested=automatic_lanes(std::thread::hardware_concurrency());
    if(requested>max_lanes)throw std::invalid_argument("too many raster compiler lanes");
    const auto lanes=std::min(jobs.size(),std::size_t(requested));
    using Clock=std::chrono::steady_clock;
    const auto elapsed=[](Clock::time_point begin) {
        return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
    };
    const auto start=Clock::now();
    Timings stats{jobs.size()};
    struct Result {
        std::unique_ptr<At1VkRenderPipelineImpl,decltype(&at1VkRenderPipelineRelease)>
            pipeline{nullptr,at1VkRenderPipelineRelease};
        double ms{};
    };
    std::vector<Result> results(jobs.size());
    std::atomic_size_t next{};
    const auto drain=[&] {
        for(;;) {
            const auto i=next.fetch_add(1,std::memory_order_relaxed);
            if(i>=jobs.size())return;
            const auto begin=Clock::now();
            results[i].pipeline.reset(jobs[i]->source->create(device));
            results[i].ms=elapsed(begin);
        }
    };
    {
        // Destruction joins all workers before any result, layout or shader
        // can be released, including when the owner's preparation throws.
        std::vector<std::jthread> workers;
        workers.reserve(lanes-1);
        for(;stats.lanes<lanes;++stats.lanes) {
            try {workers.emplace_back(drain);}
            catch(const std::system_error &) {break;} // existing lanes and owner drain the queue
        }
        const auto begin=Clock::now();
        if(!prepare())return std::nullopt;
        stats.utility_ms=elapsed(begin);
        drain();
    }
    for(std::size_t i=0;i<jobs.size();++i) {
        if(!results[i].pipeline && !jobs[i]->source->optional())
            throw std::runtime_error("Cannot create required native raster program");
        stats.driver_call_sum_ms+=results[i].ms;
        stats.driver_call_max_ms=std::max(stats.driver_call_max_ms,results[i].ms);
    }
    for(std::size_t i=0;i<jobs.size();++i) {
        jobs[i]->pipeline=results[i].pipeline.release();
        jobs[i]->source.reset();
    }
    stats.ms=elapsed(start);
    return stats;
}
} // namespace raster_compiler
} // namespace ps2::renderer::gpu
