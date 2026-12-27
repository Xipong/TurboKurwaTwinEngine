#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <variant>
#include <vector>

// Immutable renderer inputs. Source format parsing and actor transforms
// belong to the adapter publishing these images.
namespace at1::scene_input {

// One 256x256 indexed page with a PSMCT16 palette.
struct IndexedImage {
    static constexpr unsigned width=256,height=256;
    std::array<std::uint16_t,256> palette{};
    std::vector<std::uint8_t> indices;
};

// Opacity is authored by the material, not inferred from the sprite or the
// atlas. In particular, a palette entry with RGB=0 and bit 15 set is not a
// clear texel. Expansion defaults to straight RGBA8; an immutable upload may
// instead premultiply the palette before looking up the image's pixels.
struct Opacity {
    std::uint8_t zero, unflagged, flagged;
};
using Pixel = std::array<std::uint8_t,4>;
enum class AlphaEncoding { straight, premultiplied };

inline bool expand(const IndexedImage &source, Opacity opacity, std::span<Pixel> pixels,
                   AlphaEncoding encoding=AlphaEncoding::straight) noexcept {
    constexpr auto count = IndexedImage::width * IndexedImage::height;
    if (source.indices.size()!=count || pixels.size()!=count ||
        (encoding!=AlphaEncoding::straight && encoding!=AlphaEncoding::premultiplied)) return false;
    std::array<Pixel,256> colors;
    const auto expand5=[](unsigned value) {
        value &= 31;
        // A PSMCT16 CLUT supplies the high five bits of each RGB channel.
        return static_cast<std::uint8_t>(value<<3);
    };
    for (unsigned i=0;i<colors.size();++i) {
        const auto value=source.palette[i];
        colors[i]={expand5(value),expand5(value>>5),expand5(value>>10),
            value&0x8000 ? opacity.flagged : value ? opacity.unflagged : opacity.zero};
        if (encoding==AlphaEncoding::premultiplied)
            for (unsigned channel=0;channel<3;++channel)
                colors[i][channel]=static_cast<std::uint8_t>((unsigned(colors[i][channel])*colors[i][3]+127)/255);
    }
    for (unsigned i=0;i<count;++i) pixels[i]=colors[source.indices[i]];
    return true;
}

struct Material {
    // Add/subtract RGB sample straight color and raw alpha independently.
    // Coverage composition consumes an explicitly produced surface mask.
    enum class Blend : std::uint8_t {
        source_over, additive, modulated_add_rgb, subtractive_rgb,
        // A produced surface supplies coverage; tint supplies straight RGB
        // and opacity (128/128 is unity). Composition reads the destination
        // before each quad, allowing opacity above one without a clamped
        // fixed-function blend factor. Destination alpha is preserved.
        coverage_source_over_rgb,
        // RGB uses premultiplied source-over, while alpha stores the newest
        // sample, including zero. Its output may retain RGB with zero alpha;
        // consumers must select the corresponding surface coverage policy.
        source_over_replace_alpha,
    };
    enum class Coverage : std::uint8_t {
        alpha,
        // Binary mask: any nonzero color or alpha channel is covered. This
        // preserves colored history after a transparent alpha-replacing draw.
        nonzero_color_or_alpha,
    };
    enum class AlphaCompare : std::uint8_t {
        always, never, less, less_equal, equal, greater_equal, greater, not_equal,
    };
    struct AlphaTest {
        AlphaCompare compare = AlphaCompare::always;
        std::uint8_t reference{}; // round-to-nearest UNORM8 after texture and tint modulation
        bool operator==(const AlphaTest &) const = default;
    };
    std::array<float,4> tint{1,1,1,1}; // straight color multipliers
    Blend blend = Blend::source_over;
    AlphaTest alpha{};
    bool depth_write{}; // retain the target's depth comparison
    std::uint16_t rgb_weight=256; // strength for the RGB-only methods, in 1/256 units
    // Surface consumers may derive binary opacity from a producer that keeps
    // RGB history while replacing alpha. Immutable image draws use alpha.
    Coverage coverage = Coverage::alpha;

    constexpr bool uses_straight_sampling() const noexcept {
        return blend==Blend::modulated_add_rgb || blend==Blend::subtractive_rgb;
    }
    constexpr bool uses_surface_coverage() const noexcept {
        return blend==Blend::coverage_source_over_rgb;
    }

    constexpr bool valid() const noexcept {
        if (blend>Blend::source_over_replace_alpha || alpha.compare>AlphaCompare::not_equal ||
            coverage>Coverage::nonzero_color_or_alpha ||
            (coverage!=Coverage::alpha && !uses_surface_coverage() && blend!=Blend::source_over && blend!=Blend::additive)) return false;
        for (auto c:tint) if (!(c>=0 && c<=4)) return false;
        if (uses_surface_coverage()) return tint[0]<=1 && tint[1]<=1 && tint[2]<=1 &&
            tint[3]<=255.f/128 && rgb_weight==256;
        return uses_straight_sampling() ? tint[3]<=255.f/128 && rgb_weight<=256 :
            tint[3]<=1 && rgb_weight==256;
    }
    static constexpr Material from_alpha128_tint(std::array<std::uint8_t,4> c, Blend blend,
                                                  std::uint16_t weight=256) noexcept {
        return {{c[0]/128.f,c[1]/128.f,c[2]/128.f,c[3]/128.f},blend,{},false,weight};
    }
    bool operator==(const Material &) const = default;
};
struct RgbaImage {
    std::uint32_t width{}, height{};
    std::vector<Pixel> pixels; // straight RGBA8; the upload owns premultiplication
};
struct Image {
    using Indexed = std::shared_ptr<const IndexedImage>;
    using Rgba = std::shared_ptr<const RgbaImage>;
    std::uint16_t ordinal{};
    std::variant<Indexed,Rgba> pixels;
    // Resources are immutable within a generation. Cache identity is not
    // the ordinal, which is local to a group and can be reused by another.
    std::uint64_t generation{};
    bool linear{};
    // The latter keeps the unscaled source alpha byte (128 = unity), and
    // requires filtering RGB and alpha independently before modulation.
    enum class Sampling { premultiplied, straight_alpha128 };
    Sampling sampling{};
};

} // namespace at1::scene_input
