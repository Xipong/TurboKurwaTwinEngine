#pragma once
#include "native_material_binding.hpp"
#include <at1/immutable_image.hpp>
#include <array>
#include <list>
#include <map>
#include <stdexcept>

namespace ps2::renderer::gpu::material {
// No mutable source addresses or page counters in GPU identity. Each lease
// pins a descriptor through recording, even when a later draw evicts it.
class MaterialCache {
    using Material=std::shared_ptr<scene::ImageMaterial>;
    using Key=::at1::texture_sampling::ImmutableImageKey<std::array<std::uint64_t,2>>;
    struct Entry {
        Key key;
        Material material;
        std::size_t bytes;
        std::uint64_t batch{};
    };
    std::size_t budget,limit,replacement_budget;
    std::list<Entry> recent;
    std::map<Key,decltype(recent)::iterator> index;
    std::size_t bytes{};
    std::uint64_t batch=1;
    std::vector<Material> recording;
    std::unique_ptr<scene::TextureResourceManager> manager;
    void remove(decltype(recent)::iterator it) {
        bytes-=it->bytes;
        index.erase(it->key);
        recent.erase(it);
    }
    At1VkDescriptorSet use(Entry &entry) {
        if(entry.batch!=batch) {
            recording.push_back(entry.material);
            entry.batch=batch;
        }
        return entry.material->group();
    }
    At1VkDescriptorSet find(const Key &key) {
        const auto it=index.find(key);
        if(it==index.end())return nullptr;
        recent.splice(recent.begin(),recent,it->second);
        return use(*it->second);
    }
    At1VkDescriptorSet retain(const Key &key,Material material,std::size_t cost) {
        // A required oversize draw keeps its lease for this recording but
        // does not evict the entire resident set to cache a single upload.
        if(cost>budget || !limit) {
            recording.push_back(std::move(material));
            return recording.back()->group();
        }
        while(!recent.empty() && (bytes>budget-cost || recent.size()>=limit))remove(std::prev(recent.end()));
        recent.push_front({key,std::move(material),cost});
        index.emplace(key,recent.begin());
        bytes+=cost;
        return use(recent.front());
    }
public:
    explicit MaterialCache(std::size_t bytes=96u<<20,std::size_t entries=2048,std::size_t expansion=64u<<20)
        :budget(bytes),limit(entries),replacement_budget(expansion) {}
    // The original publication already identifies all mips, CLUT and sampler.
    At1VkDescriptorSet original(const std::shared_ptr<const void> &owner) {
        return find({owner,owner.get(),{}});
    }
    At1VkDescriptorSet upload(const std::shared_ptr<const void> &owner,At1VkDevice device,
            const scene::MaterialPipeline &pipeline,const ImageBinding &binding,unsigned w,unsigned h,
            std::span<const std::uint32_t> pixels,unsigned levels) {
        auto material=std::make_shared<scene::ImageMaterial>();
        if(!material->upload(pipeline,device,w,h,std::as_bytes(pixels),binding.linear(),
                             binding.encoding(),binding.repeat(),levels))
            throw std::runtime_error("Native material texture import failed");
        return retain({owner,owner.get(),{}},std::move(material),pixels.size_bytes());
    }
    At1VkDescriptorSet replacement(const std::shared_ptr<const at1::image::Rgba> &image,At1VkDevice device,
            const scene::MaterialPipeline &pipeline,const ImageBinding &binding) {
        const auto sampling=((binding.tex0>>20)&0x7fff)|(std::uint64_t(binding.filter)<<15)|
                            (std::uint64_t(binding.premultiply)<<17);
        const Key key{image,image->rgba.data(),{sampling,binding.clamp}};
        if(auto set=find(key))return set;
        const auto rgba=binding.prepare(*image,replacement_budget);
        if(!rgba)return nullptr;
        const auto pixels=std::as_bytes(std::span(rgba->pixels));
        Material material;
        if(!binding.repeat() && pixels.size()<=scene::TextureResourceManager::image_budget) {
            if(!manager)manager=std::make_unique<scene::TextureResourceManager>(pipeline,device);
            using Image=at1::scene_input::Image;
            const Image authored{0,rgba,0,binding.linear(),binding.premultiply ?
                Image::Sampling::premultiplied : Image::Sampling::straight_alpha128};
            if(!manager->acquire({&authored,1},{},{&material,1}))return nullptr;
        } else {
            // TextureResourceManager's authored sampler is clamp-only. Keep
            // the repeat axes via its underlying immutable material uploader.
            material=std::make_shared<scene::ImageMaterial>();
            if(!material->upload(pipeline,device,rgba->width,rgba->height,pixels,binding.linear(),
                                 binding.encoding(),binding.repeat()))return nullptr;
        }
        return retain(key,std::move(material),pixels.size());
    }
    // The recorded scene and Vulkan encoder take their own descriptor refs
    // before this handoff. CPU source snapshots need not survive submission.
    void submitted() { recording.clear();++batch; }
    void advance() {
        for(auto it=recent.begin();it!=recent.end();) {
            auto current=it++;
            if(current->key.payload.expired())remove(current);
        }
    }
};
} // namespace ps2::renderer::gpu::material
