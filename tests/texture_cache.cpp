#include <at1/texture_resource_manager.hpp>

#include <algorithm>
#include <array>

namespace scene = at1::vulkan_scene;
using Manager = scene::TextureResourceManager;

// An allocation-limited device. Observe texture identity and transfers at
// the device boundary without requiring a Vulkan driver or a game.
struct At1VkDeviceImpl {} device;
struct At1VkDescriptorSetLayoutImpl {} layout;
struct At1VkTextureImpl { std::size_t bytes; unsigned id, refs; };
struct At1VkDescriptorSetImpl { At1VkTexture texture; bool linear; };
static std::size_t live;
static unsigned allocations, uploads;

extern "C" At1VkStatus at1VkDeviceGetLimits(At1VkDevice, At1VkLimits *limits) {
    limits->maxTextureDimension2D=4096;
    return At1VkStatus_Success;
}
extern "C" At1VkTexture at1VkDeviceCreateTexture(At1VkDevice, const At1VkTextureDescriptor *d) {
    const auto bytes=std::size_t(d->size.width)*d->size.height*4;
    if (live+bytes>Manager::image_budget) return nullptr;
    live+=bytes;
    return new At1VkTextureImpl{bytes,++allocations,1};
}
extern "C" At1VkTexture at1VkTextureAddRef(At1VkTexture t) { ++t->refs; return t; }
extern "C" void at1VkTextureRelease(At1VkTexture t) {
    if (!--t->refs) { live-=t->bytes; delete t; }
}
extern "C" void at1VkDescriptorSetRelease(At1VkDescriptorSet d) {
    at1VkTextureRelease(d->texture);
    delete d;
}
extern "C" At1VkBool at1VkUploadTexture(At1VkDevice, const At1VkTexelCopyTextureInfo *,
        const void *, std::size_t, const At1VkTexelCopyBufferLayout *, const At1VkExtent3D *) {
    ++uploads;
    return true;
}
extern "C" At1VkBool at1VkUploadRgba8MipChain(At1VkDevice, At1VkTexture, std::uint32_t,
                                               const At1VkRgba8MipData *) { return false; }
namespace at1::vulkan_scene {
bool MaterialPipeline::init(At1VkDevice, NearDepth, bool) { materials_=&layout; return true; }
MaterialPipeline::~MaterialPipeline() = default;
At1VkDescriptorSet MaterialPipeline::create_material(At1VkDevice, At1VkTexture t, bool linear, unsigned) const {
    return new At1VkDescriptorSetImpl{at1VkTextureAddRef(t),linear};
}
}

int main() {
    scene::MaterialPipeline materials;
    if (!materials.init(&device,scene::NearDepth::small)) return 1;
    Manager manager(materials,&device);
    constexpr auto count=Manager::max_images;
    std::array<at1::scene_input::Image,count> images;
    std::array<std::shared_ptr<scene::ImageMaterial>,count> out;
    std::array<unsigned,count> ids;
    for (unsigned i=0;i<count;++i) {
        auto pixels=std::make_shared<at1::scene_input::RgbaImage>();
        pixels->width=512;
        pixels->height=256;
        pixels->pixels.assign(pixels->width*pixels->height,{std::uint8_t(i),0,0,255});
        images[i]={std::uint16_t(i),pixels};
    }
    if (!manager.acquire(images,{},out) || uploads!=count) return 2;
    for (unsigned i=0;i<count;++i) ids[i]=out[i]->group()->texture->id;

    // Change all samplers in reverse draw order. No new texels are needed.
    out={};
    std::reverse(images.begin(),images.end());
    for (auto &image : images) image.linear=true;
    if (!manager.acquire(images,{},out) || uploads!=count) return 3;
    for (unsigned i=0;i<count;++i) {
        const auto group=out[i]->group();
        if (!group->linear || group->texture->id!=ids[images[i].ordinal]) return 4;
    }

    // Replace half the images and change the filter on the other half.
    out={};
    std::reverse(images.begin(),images.end());
    for (unsigned i=0;i<count/2;++i) ++images[i].generation;
    for (unsigned i=count/2;i<count;++i) images[i].linear=false;
    if (!manager.acquire(images,{},out) || uploads!=count+count/2) return 5;
    for (unsigned i=0;i<count;++i) {
        const auto group=out[i]->group();
        const bool changed=i<count/2;
        if (group->linear!=changed || (group->texture->id!=ids[i])!=changed) return 6;
    }
    out={};
    manager.reset();
    return live ? 7 : 0;
}
