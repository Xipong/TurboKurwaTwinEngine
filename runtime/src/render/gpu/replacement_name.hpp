#pragma once
#include "pcsx2_replacement_key.hpp"

#include <array>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

namespace ps2::renderer::gpu::replacement {
struct NormalizedName {
    std::string key;
    std::uint32_t compatible_bits = 0;
};

inline std::string dds_stem(std::string name) {
    for (char &c : name) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    if (!name.ends_with(".dds")) return {};
    name.resize(name.size() - 4);
    return name;
}

// Texture hash, optional CLUT hash, optional region, then the GS format.
// Both the original packed signed endpoints and newer WxH names address
// the same replacement. Reject malformed files before indexing any key.
inline NormalizedName replacement_name(std::string_view stem) {
    using artonelico::hd::ReplacementKey;
    std::array<std::string_view, 4> fields;
    unsigned count = 0;
    for (;;) {
        if (count == fields.size()) return {};
        const auto dash = stem.find('-');
        fields[count++] = stem.substr(0, dash);
        if (dash == stem.npos) break;
        stem.remove_prefix(dash + 1);
    }
    const auto parse = [](std::string_view field, auto &value, int base = 16) {
        if (field.empty() || (base == 16 && field.size() > 16)) return false;
        const auto end = field.data() + field.size();
        const auto result = std::from_chars(field.data(), end, value, base);
        return result.ec == std::errc{} && result.ptr == end;
    };
    ReplacementKey key;
    if (count < 2 || fields[count - 1].size() != 8 || !parse(fields[0], key.tex0_hash) ||
        !parse(fields[count - 1], key.bits)) return {};
    key.bits &= ~(1u << 14); // Ignore the historical TCC bit.
    const auto format = key.bits & 63u;
    unsigned index = 1;
    if (ReplacementKey::has_palette(format)) {
        if (index >= count - 1 || !parse(fields[index++], key.clut_hash)) return {};
    } else if (format != 0 && format != 1 && format != 2 && format != 10 &&
               (format < 48 || format > 58)) return {};
    if (index < count - 1) {
        auto region = fields[index++];
        if (!region.starts_with('r')) return {};
        region.remove_prefix(1);
        const auto x = region.find('x');
        if (x != region.npos) {
            if (!parse(region.substr(0, x), key.region_width, 10) ||
                !parse(region.substr(x + 1), key.region_height, 10) ||
                key.region_width > 65535 || key.region_height > 65535) return {};
        } else {
            std::uint64_t packed{};
            if (!parse(region, packed)) return {};
            const auto left = std::int16_t(packed), right = std::int16_t(packed >> 16);
            const auto top = std::int16_t(packed >> 32), bottom = std::int16_t(packed >> 48);
            if (right < left || bottom < top) return {};
            key.region_width = unsigned(right - left);
            key.region_height = unsigned(bottom - top);
        }
        if (!key.region_width && !key.region_height) return {};
    }
    if (index != count - 1) return {};
    return {key.lookup_name(), key.bits};
}
} // namespace ps2::renderer::gpu::replacement
