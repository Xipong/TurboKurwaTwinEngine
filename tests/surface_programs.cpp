#include "surface_programs.hpp"
#include <atomic>
#include <cassert>

using namespace ps2::renderer::gpu;
static std::atomic<int> live{},loads{};
static bool fail=true;
At1VkShaderModule at1VkLoadShaderProgram(At1VkDevice,At1VkShaderProgram) {
    ++loads;return reinterpret_cast<At1VkShaderModule>(1);
}
At1VkPipelineLayout at1VkDeviceCreatePipelineLayout(At1VkDevice,const At1VkPipelineLayoutDescriptor *) {
    return reinterpret_cast<At1VkPipelineLayout>(1);
}
At1VkRenderPipeline at1VkDeviceCreateRenderPipeline(At1VkDevice,const At1VkRenderPipelineDescriptor *d) {
    if(fail && d->fragment->targets->blend.blendEnable)return nullptr;
    ++live;return reinterpret_cast<At1VkRenderPipeline>(1);
}
void at1VkShaderModuleRelease(At1VkShaderModule) {}
void at1VkPipelineLayoutRelease(At1VkPipelineLayout) {}
void at1VkRenderPipelineRelease(At1VkRenderPipeline) {--live;}

int main() {
    SurfaceProgramCache programs;
    auto get=[&](auto format) {
        return programs.select(nullptr,format,nullptr,nullptr,reinterpret_cast<At1VkDescriptorSetLayout>(1),true);
    };
    constexpr auto a=At1VkTextureFormat_RGBA8Unorm,b=At1VkTextureFormat_BGRA8Unorm;
    assert(!get(a) && !live && programs.empty());
    fail=false;
    const auto *first=get(a);
    assert(first && first->window && first->field_marker && live==7 && loads==3);
    fail=true;
    assert(!get(b) && live==7 && first==get(a));
    fail=false;
    assert(get(b)!=first && first==get(a) && live==14 && loads==3);
    programs.clear();
    assert(!live);
    const auto *plain=programs.select(nullptr,b,nullptr,nullptr);
    assert(plain && !plain->window && !plain->field_marker && live==5 && loads==5);
}
