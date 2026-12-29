#pragma once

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
    bool operator==(const PaletteSource &) const = default;
    explicit operator bool() const { return bool(image); }
};

} // namespace ps2::scene_source
