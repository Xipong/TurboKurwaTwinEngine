#pragma once
#include "at1_dds_file.hpp"
#include "at1_image_data.hpp"
#include <cstring>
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
inline at1::image::BlockPayload match_blocks(at1::dds::File &input,
        std::vector<at1::image::BlockPayload> candidates) {
    std::erase_if(candidates,[&](const auto &blocks) { return blocks.size()*4!=input.layout().bytes; });
    if (candidates.empty() || !input.visit_base([&](std::size_t offset,std::span<const char> chunk) {
        std::erase_if(candidates,[&](const auto &blocks) {
            return std::memcmp(chunk.data(),blocks.data()+offset/4,chunk.size())!=0;
        });
        return !candidates.empty();
    })) return {};
    return std::move(candidates.front());
}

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
