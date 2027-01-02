#pragma once
#include "at1_image_data.hpp"
#include "replacement_stream.hpp"
#include <algorithm>
#include <bit>
#include <compare>
#include <span>
#include <at1/texture_resource_manager.hpp>

namespace ps2::renderer::gpu::material {
namespace scene=at1::vulkan_scene;

// Native material uploads take UNORM alpha, while both GS and compatible DDS
// store unity as 128. TCC belongs to the binding, never to the filename.
inline std::uint32_t texture_color(std::uint32_t color,bool tcc) {
    const unsigned alpha=tcc?std::min(255u,(color>>24)*2):255u;
    return (color&0xffffff)|(alpha<<24);
}
enum class TextureFilter { nearest, linear, cutout };

struct ImageBinding {
    std::uint64_t tex0,clamp;
    TextureFilter filter;
    bool premultiply;
    auto operator<=>(const ImageBinding &) const = default;
    bool linear() const { return filter!=TextureFilter::nearest; }
    unsigned repeat() const {
        // REGION_REPEAT is decoded into a periodic chart by LocalTexture.
        // The sampler must still wrap outside it, including bilinear taps.
        const auto wraps=[](unsigned mode) { return mode==0 || mode==3; };
        return unsigned(wraps(clamp&3)) | (unsigned(wraps((clamp>>2)&3))<<1);
    }
    auto encoding() const {
        using E=scene::ImageMaterial::Encoding;
        return premultiply ? E::premultiply : E::preserve_straight;
    }
    // Linear filtering may sample masks authored for point sampling.
    // Their transparent palette entries can carry unrelated key colors. Give
    // each bilinear footprint a one-texel RGB gutter without touching coverage.
    // A filled texel keeps zero alpha, so it never feeds the next one.
    template<class T>
    void pad_cutout(std::span<T> pixels,unsigned width,unsigned height) const {
        if(filter!=TextureFilter::cutout)return;
        using Pixel=at1::scene_input::Pixel;
        for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
            auto &dst=pixels[y*width+x];
            if(std::bit_cast<Pixel>(dst)[3])continue;
            unsigned rgb[3]{},weight=0;
            for(unsigned j=y?y-1:0;j<=std::min(y+1,height-1);++j)
                for(unsigned i=x?x-1:0;i<=std::min(x+1,width-1);++i) {
                    const auto src=std::bit_cast<Pixel>(pixels[j*width+i]);
                    for(unsigned c=0;c<3;++c)rgb[c]+=src[c]*src[3];
                    weight+=src[3];
                }
            if(weight) {
                Pixel edge{};
                for(unsigned c=0;c<3;++c)edge[c]=(rgb[c]+weight/2)/weight;
                dst=std::bit_cast<T>(edge);
            }
        }
    }
    // Vertices name the full TEX0 chart. A replacement of a
    // subrectangle must preserve that chart, including its clamped gutters.
    std::shared_ptr<const at1::scene_input::RgbaImage> prepare(const at1::image::Rgba &dds,std::size_t budget) const {
        using namespace ps2::renderer::gpu::replacement;
        if (!dds.width || !dds.height || std::uint64_t(dds.width)*dds.height!=dds.rgba.size()) return {};
        const auto region=source_region(tex0,clamp);
        const unsigned w=1u<<((tex0>>26)&15),h=1u<<((tex0>>30)&15);
        const auto axis=[](unsigned extent,unsigned cropped,unsigned pixels) {
            if(!cropped)return pixels;
            return pixels%cropped || pixels/cropped>8192/extent ? 0u : (pixels/cropped)*extent;
        };
        const auto width=axis(w,region.width,dds.width),height=axis(h,region.height,dds.height);
        if(!width || !height || width>8192 || height>8192 ||
           std::uint64_t(width)*height*4>budget)return {};
        const auto x0=region.x*(width/w),y0=region.y*(height/h);
        auto image=std::make_shared<at1::scene_input::RgbaImage>();
        image->width=width;image->height=height;
        image->pixels.resize(std::size_t(width)*height);
        const bool tcc=(tex0>>34)&1;
        for(unsigned y=0;y<height;++y) {
            const auto row=(std::clamp(y,y0,y0+dds.height-1)-y0)*dds.width;
            for(unsigned x=0;x<width;++x) {
                const auto color=dds.rgba[row+std::clamp(x,x0,x0+dds.width-1)-x0];
                image->pixels[y*width+x]=std::bit_cast<at1::scene_input::Pixel>(texture_color(color,tcc));
            }
        }
        pad_cutout(std::span(image->pixels),width,height);
        return image;
    }
};
} // namespace ps2::renderer::gpu::material
