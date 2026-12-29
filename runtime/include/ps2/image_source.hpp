#pragma once

#include "ps2/gs_types.hpp"
#include <compare>
#include <cstdint>

namespace ps2::scene_source {

// One object/part/bank addresses the transfer, queued draw and publication.
// The registry assigns a fresh revision when the bytes at this address change.
struct ImageSource {
    static constexpr std::uint64_t native_bit=std::uint64_t{1}<<63;
    std::uint64_t object{};
    std::uint32_t part{},bank{};
    auto operator<=>(const ImageSource &) const =default;
    bool native() const { return (object&native_bit)!=0; }
    explicit operator bool() const { return object!=0; }
};

// A material selects both an uploaded palette asset and its source layout.
// Values are captured by its author before queueing; retained draws never
// consult a mutable CLUT slot or the source descriptor again.
struct PaletteSource {
    enum class Order : std::uint32_t { linear,index4,index8 };
    ImageSource image{};
    std::uint32_t first{},count{},row{},column{};
    Order order{Order::linear};

    // first labels the guest destination. count describes the owned source,
    // starting at (column,row), even when the CLUT write wraps or saturates.
    constexpr bool valid_extent() const noexcept {
        return first<512 && count && count<=512;
    }
    static constexpr PaletteSource for_texture(ImageSource id,std::uint64_t tex0) noexcept {
        const auto format=unsigned(tex0>>20)&63u;
        const auto colors=gs::palette_entries(format);
        if (!colors) return {};
        const auto layout=((tex0>>55)&1u) ? Order::linear :
            gs::is_eight(format) ? Order::index8 : Order::index4;
        return {id,gs::clut_range(tex0).first,colors,0,0,layout};
    }
    bool operator==(const PaletteSource &) const = default;
    explicit operator bool() const { return bool(image); }
};

} // namespace ps2::scene_source
