#pragma once

#include "at1_hd_xxhash.h"
#include "native_image_resources.hpp"
#include "pcsx2_replacement_key.hpp"
#include "replacement_stream.hpp"

namespace ps2::renderer::gpu::replacement {

// The external filename describes the logical GS samples. Keep a level's
// digest independent from the palette so changing only the CLUT can reuse it.
inline std::optional<std::uint64_t> level_digest(const hw::native_image::Image &image,
        unsigned width,unsigned height,Region region) {
    if (!width || !height || width>1024 || height>1024 || !image.complete() ||
        region.x>1024-width || region.y>1024-height ||
        (!gs::is_indexed(image.format) && image.format!=0)) return {};
    XXH3_state_t state;
    XXH3_64bits_reset(&state);
    const auto update=[&](const void *bytes,std::size_t length) { XXH3_64bits_update(&state,bytes,length); };
    if (!stream_level(image,width,height,region,update)) return {};
    return XXH3_64bits_digest(&state);
}

inline std::string lookup_name(std::uint64_t digest,std::uint64_t tex0,std::uint64_t texa,Region region,
        unsigned palette_format,std::span<const std::uint32_t> palette) {
    const auto count=gs::palette_entries(unsigned(tex0>>20)&63u);
    if (palette.size()!=count || (count && !hw::native_image::palette_format(palette_format))) return {};
    std::uint64_t palette_hash=0;
    if (count) {
        std::array<std::uint32_t,256> expanded;
        if (palette_format==2 || palette_format==10) {
            for (unsigned i=0;i<count;++i)
                expanded[i]=hw::native_image::expand16(palette[i],texa&255u,(texa>>32)&255u,texa&0x8000u);
            palette=std::span(expanded).first(count);
        }
        palette_hash=XXH3_64bits(palette.data(),palette.size_bytes());
    }
    return artonelico::hd::ReplacementKey::from_compatible_hashes(digest,palette_hash,
        tex0,texa,region.width,region.height).lookup_name();
}

} // namespace ps2::renderer::gpu::replacement
