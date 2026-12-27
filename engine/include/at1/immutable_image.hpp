#pragma once

#include <compare>
#include <functional>
#include <memory>

namespace at1::texture_sampling {

// A derived mip suffix and a filter choice do not change the source pixels.
// A different decoding of the same bytes can change them.
struct PixelLayout {
    unsigned width{},height{},source_format{};
    bool transcode{};
    auto operator<=>(const PixelLayout &) const = default;
};

// A publication may own multiple immutable slices. Only a descriptor
// cache needs sampling state in its layout. A pixel cache uses PixelLayout.
template<class Layout=PixelLayout>
struct ImmutableImageKey {
    std::weak_ptr<const void> payload;
    const void *origin{};
    Layout layout{};
    bool operator<(const ImmutableImageKey &other) const {
        if(payload.owner_before(other.payload))return true;
        if(other.payload.owner_before(payload))return false;
        if(origin!=other.origin)return std::less<const void *>{}(origin,other.origin);
        return layout<other.layout;
    }
};

} // namespace at1::texture_sampling
