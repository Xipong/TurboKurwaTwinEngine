#include "scene_depth.hpp"
#include <cassert>

using namespace ps2::renderer::gpu::hw;
using Rect=scene_snapshot_batch::Rect;
struct At1VkTextureImpl { At1VkTextureDescriptor desc; };
static int remaining=9,live=0;
At1VkTexture at1VkDeviceCreateTexture(At1VkDevice,const At1VkTextureDescriptor *desc) {
    if(!remaining--)return nullptr;
    ++live;
    return new At1VkTextureImpl{*desc};
}
void at1VkTextureRelease(At1VkTexture image) { if(image){delete image;--live;} }

int main() {
    struct Entry { unsigned id,bytes; };
    SpareBackings<Entry,3> spares;
    auto cost=[](const Entry &v){return v.bytes;};
    auto insert=[&](unsigned id,unsigned bytes) {
        auto item=std::make_unique<Entry>(Entry{id,bytes});
        spares.offer(item,100,cost);
        return !item;
    };
    assert(insert(7,20) && insert(3,30) && insert(8,70));
    assert(!insert(0,101));
    assert(!spares.take([](const Entry &v){return v.id==3;}));
    assert(spares.take([](const Entry &v){return v.id==7;}));
    assert(insert(4,20) && insert(5,10) && insert(6,96));
    assert(spares.take([](const Entry &v){return v.id==6;}));
    assert(!spares.take([](const Entry &){return true;}));

    static std::uint64_t used=0;
    struct Plane {
        At1VkTexture texture{};
        std::uint64_t bytes{},recording{};
        void reset() {
            if(texture)at1VkTextureRelease(std::exchange(texture,nullptr));
            used-=std::exchange(bytes,0);
        }
        ~Plane(){reset();}
    };
    {
        FeedbackCache<Plane,1> cache;
        remaining=9;
        auto acquire=[&](unsigned w,bool get=true) {
            return cache.image(nullptr,{w,1},{4,1},get,used,24,nullptr);
        };
        assert(!acquire(2,false));
        auto *first=acquire(2);
        assert(first && used==8 && acquire(2,false)==first);
        assert(acquire(4) && !acquire(3) && used==24);
        cache.next_recording();
        assert(!acquire(3) && !acquire(2,false) && used==16);
        assert(acquire(1) && used==20);
        At1VkTexture t=allocate_feedback(nullptr,1,1,At1VkTextureFormat_RGBA8Unorm,false);
        std::uint64_t size=4;
        assert(cache.retain(1,1,t,size) && !t && !size);
        assert(!cache.reuse(2,1,t,size));
        assert(cache.reuse(1,1,t,size) && t && size==4);
        at1VkTextureRelease(t);
    }
    assert(!live);
    const Rect all{0,0,16,8},left{0,0,4,8},right{12,0,4,8},gap{4,0,8,8};
    DepthContents z;
    z.mark_native_depth_write(~0u,false,left);
    z.mark_native_depth_write(~0u,false,right);
    assert(z.has_independent_writes() && !z.integer_pending_in(gap));
    std::uint64_t area=0;
    auto publish=[&](Rect r){assert(r==left || r==right);area+=r.area();};
    z.export_regions(all,left,publish);
    assert(area==32 && z.integer_pending_in(right) && !z.integer_pending_in(left));
    z.export_regions(all,{},publish);
    assert(area==64 && z.authority==DepthAuthority::paired);
    z.native_write(true,0xffff,true);
    z.mark_native_depth_write(0xffff,true,all);
    z.export_regions(all,gap,[&](Rect r){assert(r==gap);});
    assert(z.integer_pending_in(right) && !z.integer_pending_in(gap));
    z.export_regions(all,{},publish);
    assert(area==128 && z.authority==DepthAuthority::paired_from_raster);
    assert(z.supports_native_compare(0xffff));
    z.native_write(false,0xffffffffu);
    assert(!z.raster_supplies_integer() && !z.supports_native_compare(0xffffffu));

    {
        SceneSeed seed;
        const At1VkImageSize extent{16,8,1};
        assert(seed.prepare(nullptr,extent,{SeedDepthValue{1,true},false}));
        const auto color=seed.color;
        remaining=1;
        assert(!seed.prepare(nullptr,extent,{}));
        assert(seed.color==color && !seed.exact && !seed.depth && seed.revision==1 && live==1);
        remaining=4;
        assert(seed.prepare(nullptr,extent,{}));
        assert(seed.depth && seed.exact && seed.revision==2 && live==3);
        assert(seed.prepare(nullptr,extent,{{},true}));
        assert(seed.depth && !seed.exact && live==2);
    }
    assert(!live);
    auto desc=scene_color_descriptor(16,8,true,false);
    assert(desc.trackDisplayPaint && (desc.usage&At1VkTextureUsage_TransferDst));
    assert(!(desc.usage&At1VkTextureUsage_InputAttachment));
    desc=scene_color_descriptor(16,8,false,true);
    assert(!desc.trackDisplayPaint && !(desc.usage&At1VkTextureUsage_TransferDst));
    assert(desc.usage&At1VkTextureUsage_InputAttachment);
}
