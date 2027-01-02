#include "descriptor_cache.hpp"
#include <cassert>

struct At1VkDescriptorSetImpl { int refs{}; };
struct At1VkRenderPipelineImpl {};
void at1VkDescriptorSetAddRef(At1VkDescriptorSet set) {++set->refs;}
void at1VkDescriptorSetRelease(At1VkDescriptorSet set) {assert(set && set->refs>0);--set->refs;}

int main() {
    using namespace ps2::renderer::gpu::hw;
    DescriptorCache<unsigned,int,2,1> cache;
    At1VkDescriptorSetImpl a{1}, b{1}, c{1};
    bool hit=false;
    auto pin=std::make_shared<int>(7);
    auto fail=[]() -> At1VkDescriptorSet {return nullptr;};
    assert(cache.get(1,pin,[&]{return &a;},hit,true)==&a && !hit);
    assert(cache.get(2,[&]{return &b;},hit)==&b && !hit);
    assert(cache.get(1,fail,hit)==&a && hit);
    assert(!cache.get(3,fail,hit) && !hit && b.refs==1);
    assert(cache.get(3,[&]{return &c;},hit)==&c && !hit && b.refs==0);
    assert(cache.pins(pin.get())==1 && pin.use_count()==2);
    cache.release_surface_inputs([](unsigned key){return key==1;});
    assert(a.refs==0 && pin.use_count()==1 && cache.get(3,fail,hit)==&c);
    cache.begin_source(2);
    assert(c.refs==0 && !cache.get(3,fail,hit));
    DescriptorCache<unsigned,int,2,4> hashed;
    hashed.get(22,pin,[&]{++a.refs;return &a;},hit);
    hashed.release_texture(pin.get());
    assert(!a.refs && !hashed.get(22,fail,hit));

    PageDescriptorCache pages;
    PageDescriptorCache::Key key{};
    key.range=16;
    auto bind=[&](auto offset){return pages.bind(key,offset,true,[&](bool dynamic){
        assert(dynamic==(offset<=UINT32_MAX));++b.refs;return &b;
    });};
    auto first=bind(4ull), second=bind(24ull);
    assert(first.offset==4 && second.offset==24 && b.refs==3);
    key.range=32;
    assert(!pages.bind(key,0,true,[&](bool){return fail();}) && b.refs==3);
    auto fixed=bind(1ull<<32);
    assert(!fixed.offset && b.refs==4);
    pages.reset();
    first.reset();second.reset();fixed.reset();
    assert(!b.refs);
    RasterPipelineIndex index;
    At1VkRenderPipelineImpl pipeline;
    index.emplace(42,&pipeline);
    assert(index.find(42)==&pipeline && !index.find(43));
    index.clear();
    assert(!index.find(42));
}
