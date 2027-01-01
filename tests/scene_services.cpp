#include "world_mesh_packing.hpp"
#include "scene_reuse.hpp"
#include "scene_bank_copy.hpp"
#include "sprite_texture_bounds.hpp"
#include "texture_coverage.hpp"
#include "additive_ribbon.hpp"
#include "capture_completion.hpp"
#include "present_capture.hpp"
#include "ps2/independent_uv.hpp"
#include <cassert>

using namespace ps2::renderer::gpu;
using namespace ps2::scene_source;

static void mesh_windows() {
    WorldGeometry direct;
    direct.revision=1;
    direct.topology=WorldTopology::triangles;
    direct.count=3;
    direct.vertices.resize(3);
    for (unsigned i=0;i<3;++i) {
        direct.vertices[i].local={float(i==1),float(i==2),0,1};
        direct.vertices[i].rgba=0x80000000+i;
    }
    auto table=std::make_shared<WorldVertexView::Table>(direct.vertices);
    std::reverse(table->begin(),table->end());
    unsigned evaluations=0;
    auto order=std::make_shared<DeferredIndexOrder>(3,[&] {
        ++evaluations;
        return DeferredIndexOrder::Order{2,1,0};
    });
    WorldGeometry view(std::make_shared<WorldVertexView>(table,true,0,3,false,nullptr,nullptr,order));
    view.revision=2;
    view.topology=direct.topology;
    view.count=3;
    assert(valid_lease(view) && valid(view) && !evaluations);
    hw::WorldMeshPack a(direct),b(view);
    std::vector<std::uint32_t> x(a.size()),y(b.size());
    a.pack(x);
    b.pack(y);
    assert(evaluations==1 && a.traits==b.traits && !x.empty() && x==y);
    view.count=4;
    assert(!valid_lease(view));
}

static void presentation() {
    SourceSealCache<int> cache;
    SourceSealKey key{1,1,0,0,640,448,false,false};
    int calls=0;
    const auto make=[&] { return ++calls; };
    assert(cache.acquire(key,make)==1 && cache.acquire(key,make)==1);
    ++key.epoch;
    assert(cache.acquire(key,make)==2);
    ReplayReceipt<int,int> receipt;
    auto endpoint=std::make_shared<const int>(0),interval=std::make_shared<const int>(1);
    receipt.recorded(endpoint,interval,0.5f,1);
    assert(!receipt.reusable());
    receipt.submitted();
    assert(receipt.matches(endpoint,interval,0.5f,1) && !receipt.matches(endpoint,interval,1.f,1));
    receipt.recorded(endpoint,interval,1.f,1);
    receipt.submitted();
    assert(receipt.matches(endpoint,{},1.f,1) && !receipt.matches(endpoint,{},1.f,2));
    present_capture::Request request;
    assert(request.parse("3,2,2") && request.frames==std::vector<std::uint64_t>({2,3}));
    assert(!request.parse("3,0") && request.frames.size()==2);
}

int main() {
    mesh_windows();
    presentation();
}
