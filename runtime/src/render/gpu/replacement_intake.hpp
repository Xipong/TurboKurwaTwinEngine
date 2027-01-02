#pragma once
#include "at1_dds_file.hpp"
#include "at1_image_data.hpp"
#include "at1_hd_xxhash.h"
#include <type_traits>
#include <exception>
#include <memory>

namespace ps2::renderer::gpu::replacement {

// The worker charges the resident representation, not the file length. Even
// a failed read reports delivered bytes. Never publish a partial image.
template<class Image>
struct DdsResult {
    std::shared_ptr<Image> image;
    std::exception_ptr error;
    std::size_t bytes{};
    std::uint64_t read_bytes{};
};

template<class Result, class Prepare>
Result read_dds(const std::filesystem::path &path, Prepare prepare,
                const std::shared_ptr<at1::asset_input::File> &bank={},
                std::uint64_t offset=0, std::uint32_t member_bytes=0,
                std::uint32_t admitted_extent=0, bool checked_batch=false) {
    Result result;
    try {
        if (bank && !checked_batch && bank->extent()!=admitted_extent)
            throw std::runtime_error("installed texture bank extent changed since admission");
        at1::dds::File input(path,result.read_bytes,bank,offset,member_bytes,checked_batch ? admitted_extent : 0);
        result.image=prepare(input,result.bytes);
    } catch (...) {
        result.error=std::current_exception();
    }
    return result;
}

// Preserve the base level in its original compression for GPU sampling.
inline at1::image::BlockPayload read_blocks(at1::dds::File &input) {
    const auto count=input.layout().bytes/4;
    auto words=std::make_shared_for_overwrite<std::uint32_t[]>(count);
    input.read_base({words.get(),count});
    return at1::image::BlockPayload(words,count);
}

// Match an already resident base without allocating another image. The caller
// selects eligible storage, not the chunking or the byte equality criterion.
// Keep DDS reads within Core when the resident index owns shared groups.
// The index verifies exact contiguous delivery, and returns the original
// immutable blocks rather than allocating another base level.
template<class Groups>
at1::image::BlockPayload match_resident_blocks(at1::dds::File &input,
                                              const Groups &groups) {
    return groups.match_stream(input.layout().bytes,[&](auto chunk) {
        return input.visit_base(chunk);
    });
}

// Source supplies either a loose path or an already admitted bank extent.
// Describe assigns the selected identity and validates authored metadata
// before any publication, even for an alias of already resident bytes.
template<class Image,class Source,void (*Describe)(Image &,const Source &)>
struct PackedIntake : DdsResult<Image> {
    std::uint64_t digest{};
    template<class Admit,class Groups=void>
    static PackedIntake read(const Source &source,const Admit &admit,
                             const Groups *groups=nullptr,bool checked_batch=false) {
        auto result=read_dds<PackedIntake>(source.path,[&](at1::dds::File &input,std::size_t &bytes) {
            const auto &layout=input.layout();
            bytes=layout.bytes;
            at1::image::BlockPayload blocks;
            if (admit(bytes)) blocks=read_blocks(input);
            else if constexpr (!std::is_void_v<Groups>) {
                if (groups) blocks=match_resident_blocks(input,*groups);
            }
            if (blocks.empty()) return std::shared_ptr<Image>{};
            auto image=std::make_shared<Image>();
            image->width=layout.width;
            image->height=layout.height;
            image->format=layout.format;
            image->blocks=std::move(blocks);
            Describe(*image,source);
            return image;
        },source.bank,source.offset,source.bytes,source.bank_bytes,checked_batch);
        // Hash on the intake thread. Equality is still verified by the owner.
        if (result.image) result.digest=XXH3_64bits(result.image->blocks.data(),result.bytes);
        return result;
    }
};

// CPU consumers need raw GS alpha and RGBA texels, even for BC or BGRA input.
struct RgbaIntake : DdsResult<at1::image::Rgba> {
    static RgbaIntake read(const auto &source, const auto &admit) {
        using Image=at1::image::Rgba;
        return read_dds<RgbaIntake>(source.path,[&](at1::dds::File &input,std::size_t &bytes) {
            const auto &layout=input.layout();
            const auto count=std::size_t(layout.width)*layout.height;
            bytes=count*4;
            if (!admit(bytes)) return std::shared_ptr<Image>{};
            auto image=std::make_shared<Image>();
            image->width=layout.width;
            image->height=layout.height;
            image->rgba.resize(count);
            if (layout.format==4) input.read_base(image->rgba);
            else {
                std::vector<std::uint32_t> blocks(layout.bytes/4);
                input.read_base(blocks);
                at1::dds::decode_region({layout.width,layout.height,layout.format,blocks},
                                        0,0,layout.width,layout.height,image->rgba);
            }
            return image;
        });
    }
};

} // namespace ps2::renderer::gpu::replacement
