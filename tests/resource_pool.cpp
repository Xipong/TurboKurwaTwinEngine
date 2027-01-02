#include "resource_pool.hpp"

#include <cassert>
#include <cstdint>

namespace gpu = ps2::renderer::gpu;

// The device retains the descriptor it actually received, independently of
// the pool. No renderer, GPU driver or game data is needed.
struct At1VkDeviceImpl { bool ordered; bool fail{}; };
struct At1VkTextureImpl { At1VkTextureDescriptor desc; };
static unsigned live;
extern "C" At1VkBool at1VkDeviceHasFeature(At1VkDevice device,At1VkFeatureName name) {
    return device->ordered && name==At1VkFeatureName_OrderedColorAttachmentRead;
}
extern "C" At1VkTexture at1VkDeviceCreateTexture(At1VkDevice device,const At1VkTextureDescriptor *desc) {
    if(device->fail)return nullptr;
    ++live;
    return new At1VkTextureImpl{*desc};
}
extern "C" void at1VkTextureRelease(At1VkTexture t) { --live;delete t; }
extern "C" std::uint32_t at1VkTextureGetWidth(At1VkTexture t) { return t->desc.size.width; }
extern "C" std::uint32_t at1VkTextureGetHeight(At1VkTexture t) { return t->desc.size.height; }
extern "C" At1VkTextureFormat at1VkTextureGetFormat(At1VkTexture t) { return t->desc.format; }

static void ordered_attachments() {
    constexpr auto color=At1VkTextureFormat_RGBA8Unorm,depth=At1VkTextureFormat_D32Float;
    constexpr auto common=At1VkTextureUsage_TransferSrc|At1VkTextureUsage_TransferDst|At1VkTextureUsage_Sampled;
    At1VkDeviceImpl device{true},other{false};
    gpu::OrderedAttachmentPool pool;
    auto first=acquire_image(pool,&device,17,13,color);
    auto *original=first.get();
    assert(first->desc.size.layers==1 && first->desc.mipLevelCount==1);
    assert(first->desc.usage==(common|At1VkTextureUsage_ColorAttachment|At1VkTextureUsage_InputAttachment));
    auto reader=first;
    first.reset();
    auto next=acquire_image(pool,&device,17,13,color);
    assert(next.get()!=original);
    reader.reset(); // Last CPU seal submitted. No completed fence is required on this queue.
    assert(acquire_image(pool,&device,18,13,color).get()!=original);
    assert(acquire_image(pool,&device,17,14,color).get()!=original);
    assert(acquire_image(pool,&device,17,13,depth)->desc.usage==(common|At1VkTextureUsage_DepthStencilAttachment));
    assert(acquire_image(pool,&device,17,13,At1VkTextureFormat_BGRA8Unorm)->desc.usage==(common|At1VkTextureUsage_ColorAttachment));
    assert(acquire_image(pool,&other,17,13,color)->desc.usage==(common|At1VkTextureUsage_ColorAttachment));
    device.fail=true;
    bool refused=false;
    try { acquire_image(pool,&device,99,13,color); }
    catch(const std::runtime_error &) { refused=true; }
    assert(refused && live==7);
    assert(acquire_image(pool,&device,17,13,color).get()==original);
    pool.clear();
    assert(live==1 && next->desc.format==color);
}

static void completed_resources() {
    struct Storage { unsigned width,height; };
    gpu::CompletedResourcePool<Storage,2> pool;
    const auto fits=[](const Storage &s){return s.width>=8 && s.height>=4;};
    auto first=std::make_shared<Storage>(8,4);
    auto *original=first.get();
    assert(pool.exclusive(first));
    assert(pool.remember(first,0) && pool.exclusive(first));
    std::shared_ptr<const Storage> published=first;
    assert(!pool.exclusive(published) && !pool.acquire(0,fits));
    first.reset();
    assert(pool.exclusive(published));
    pool.record(original);
    pool.record(original);
    assert(!pool.exclusive(published));
    published.reset();
    pool.submitted(0); // No successful submission, so the recorded reader still protects the slot.
    assert(!pool.acquire(99,fits));
    auto small=std::make_shared<Storage>(8,3);
    assert(pool.remember(small,0));
    auto overflow=std::make_shared<Storage>(12,8);
    assert(!pool.remember(overflow,99) && pool.exclusive(overflow));
    pool.submitted(12);
    assert(!pool.remember(overflow,11));
    small.reset();
    pool.submitted(15); // Neither unrecorded slot should be retagged.
    assert(!pool.acquire(11,fits));
    auto reused=pool.acquire(12,fits);
    assert(reused.get()==original);
    assert(pool.remember(overflow,0)); // Replace the idle, undersized slot, not the held one.
    overflow.reset();
    assert(pool.acquire(0,fits)->width==12);
    pool.record(original);
    reused.reset();
    pool.submitted(18);
    const auto exact=[](const Storage &s){return s.width==8;};
    assert(!pool.acquire(17,exact) && pool.acquire(18,exact).get()==original);
    pool.clear();
    assert(!pool.acquire(18,fits));

    // An idle smaller resource stays resident when a free slot exists.
    auto narrow=std::make_shared<Storage>(8,2);
    std::weak_ptr<Storage> retained=narrow;
    assert(pool.remember(narrow,0));
    narrow.reset();
    assert(pool.remember(std::make_shared<Storage>(9,6),0));
    assert(!retained.expired() && pool.acquire(0,exact));
    pool.clear();
    assert(retained.expired());
}

int main() {
    ordered_attachments();
    assert(!live);
    completed_resources();
}
