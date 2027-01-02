#pragma once
#include "at1_hd_xxhash.h"
#include <at1/vulkan.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace ps2::renderer::gpu::hw {

// A binding borrows exact operands for as long as its group holds them.
// A texture pin is separate from the driver's ownership of the GPU image.
// Hashes select sets only; the full key must match, even on a collision.
template<class Key,class Texture,unsigned Ways,unsigned Sets>
class DescriptorCache {
    static_assert(Ways>0 && std::has_single_bit(Sets));
    static_assert(Sets==1 || std::has_unique_object_representations_v<Key>);
    struct Entry {
        Key key{};
        std::shared_ptr<Texture> texture;
        At1VkDescriptorSet group{};
        std::uint64_t used{};
    };
    std::array<Entry,Ways*Sets> entries_{};
    std::uint64_t serial_{},render_gen_{};
    Entry *recent_{};
    bool has_surface_inputs_{};
public:
    DescriptorCache()=default;
    DescriptorCache(const DescriptorCache &)=delete;
    ~DescriptorCache(){clear();}
    void clear() {
        if(!recent_)return;
        for(auto &entry:entries_) {
            if(entry.group)at1VkDescriptorSetRelease(entry.group);
            entry={};
        }
        recent_=nullptr;serial_=0;has_surface_inputs_=false;
    }
    void release_surface_inputs(auto is_surface) {
        if(!std::exchange(has_surface_inputs_,false))return;
        for(auto &entry:entries_) if(entry.group && is_surface(entry.key)) {
            at1VkDescriptorSetRelease(entry.group);
            entry={};
        }
    }
    long pins(const Texture *texture) const {
        return std::ranges::count_if(entries_,[&](const Entry &entry) {return entry.texture.get()==texture;});
    }
    void release_texture(const Texture *texture) {
        for(auto &entry:entries_) if(entry.texture.get()==texture) {
            at1VkDescriptorSetRelease(entry.group);
            entry={};
        }
    }
    void begin_source(std::uint64_t render_gen) {
        if(render_gen_!=render_gen) {clear();render_gen_=render_gen;}
    }
    template<class Create>
    At1VkDescriptorSet get(const Key &key,Create create,bool &hit) {
        return get(key,{},create,hit);
    }
    template<class Create>
    At1VkDescriptorSet get(const Key &key,const std::shared_ptr<Texture> &texture,
                         Create create,bool &hit,bool surface_input=false) {
        hit=true;
        const auto use=[&](Entry &entry) {
            recent_=&entry;entry.used=++serial_;return entry.group;
        };
        if(recent_ && recent_->group && recent_->key==key)return use(*recent_);
        auto *set=entries_.data();
        if constexpr(Sets>1)set+=(XXH3_64bits(&key,sizeof(key))&(Sets-1))*Ways;
        auto *victim=set;
        for(unsigned i=0;i<Ways;++i) {
            auto &entry=set[i];
            if(entry.group && entry.key==key)return use(entry);
            if(!entry.group || (victim->group && entry.used<victim->used))victim=&entry;
        }
        hit=false;
        // A failed admission must neither corrupt the old cache entry nor
        // release its group twice on a later clear.
        const auto group=create();
        if(!group)return nullptr;
        if(victim->group)at1VkDescriptorSetRelease(victim->group);
        *victim={key,texture,group,0};
        has_surface_inputs_|=surface_input;
        return use(*victim);
    }
};

// Draw-time PC pipeline index. Encoders alternate between few materials, so a
// direct-mapped front answers repeated selections without a bucket division or
// chain walk. The map owns every pipeline; clear() drops both views together.
class RasterPipelineIndex {
    struct Slot { std::uint64_t key{}; At1VkRenderPipeline pipeline{}; };
    std::unordered_map<std::uint64_t,At1VkRenderPipeline> pipelines_;
    std::array<Slot,64> recent_{};
    static unsigned slot(std::uint64_t key) noexcept {
        return unsigned((key*0x9e3779b97f4a7c15ull)>>58);
    }
public:
    At1VkRenderPipeline find(std::uint64_t key) {
        auto &recent=recent_[slot(key)];
        if (recent.pipeline && recent.key==key) return recent.pipeline;
        const auto found=pipelines_.find(key);
        if (found==pipelines_.end() || !found->second) return nullptr;
        recent={key,found->second};
        return found->second;
    }
    void emplace(std::uint64_t key,At1VkRenderPipeline pipeline) {
        if (pipelines_.emplace(key,pipeline).second) recent_[slot(key)]={key,pipeline};
    }
    auto begin() {return pipelines_.begin();}
    auto end() {return pipelines_.end();}
    void clear() {pipelines_.clear();recent_={};}
};

struct PageDescriptorBinding {
    At1VkDescriptorSet group{};
    std::uint32_t offset{};
    explicit operator bool() const {return group!=nullptr;}
    void reset() {
        at1VkDescriptorSetRelease(group);
        *this={};
    }
};

// Dynamic offsets share a descriptor only while both backing buffers, their
// ranges and the layout match. An encoded batch owns another reference.
class PageDescriptorCache {
public:
    struct Key {
        At1VkBuffer page{},samples{};
        At1VkDescriptorSetLayout layout{};
        std::uint64_t range{},sample_range{};
        bool operator==(const Key &) const =default;
    };
    PageDescriptorCache()=default;
    PageDescriptorCache(const PageDescriptorCache &)=delete;
    PageDescriptorCache &operator=(const PageDescriptorCache &)=delete;
    ~PageDescriptorCache() { reset(); }
    void reset() {
        if(group_)at1VkDescriptorSetRelease(std::exchange(group_,nullptr));
        key_={};
    }
    PageDescriptorBinding bind(const Key &key,std::uint64_t offset,bool dynamic,auto create) {
        if(!dynamic || offset>UINT32_MAX)return {create(false),0};
        if(!group_ || key_!=key) {
            auto next=create(true);
            if(!next)return {};
            reset();
            key_=key;
            group_=next;
        }
        at1VkDescriptorSetAddRef(group_);
        return {group_,static_cast<std::uint32_t>(offset)};
    }
private:
    Key key_{};
    At1VkDescriptorSet group_{};
};

} // namespace ps2::renderer::gpu::hw
