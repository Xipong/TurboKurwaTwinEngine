#pragma once

#include "ps2/pcm_sample.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace ps2::audio::wave {

struct StereoPcm {
    std::uint64_t data_offset{}, frames{};
    std::uint32_t sample_rate{};
    std::uint16_t bits{};
    unsigned frame_bytes() const { return 2u * (bits / 8); }
};

namespace detail {
inline std::uint16_t le16(const unsigned char *p) {
    return p[0] | (std::uint16_t(p[1]) << 8);
}
inline std::uint32_t le32(const unsigned char *p) {
    return le16(p) | (std::uint32_t(le16(p+2)) << 16);
}
} // namespace detail

// The caller has already probed the first 12 bytes for container selection.
// Read(offset, destination, size) must read exactly or return false. Walk the
// declared RIFF extent only, without buffering payloads or unknown chunks.
template<class Read>
std::optional<StereoPcm> parse_stereo_pcm(std::span<const unsigned char, 12> header,
                                          std::uint64_t file_bytes, Read &&read) {
    using detail::le16;
    using detail::le32;
    if (std::memcmp(header.data(), "RIFF", 4) || std::memcmp(header.data()+8, "WAVE", 4)) return {};
    const auto end = std::uint64_t(le32(header.data()+4)) + 8;
    if (end < 12 || end > file_bytes) return {};
    StereoPcm pcm;
    std::uint32_t data_bytes = 0;
    unsigned char b[40];
    for (std::uint64_t pos = 12; pos < end;) {
        if (end-pos < 8 || !read(pos, b, 8)) return {};
        const auto length = le32(b+4);
        const auto next = pos + 8 + length + (length & 1);
        if (next > end) return {};
        if (!std::memcmp(b, "fmt ", 4)) {
            if (pcm.bits || length < 16 || !read(pos+8, b, 16)) return {};
            pcm.bits = le16(b+14);
            pcm.sample_rate = le32(b+4);
            if ((pcm.bits != 16 && pcm.bits != 24) || le16(b+2) != 2 || !pcm.sample_rate) return {};
            const auto stride = pcm.frame_bytes();
            if (le16(b+12) != stride || le32(b+8) != std::uint64_t(pcm.sample_rate) * stride) return {};
            if (le16(b) != 1) {
                // WAVE_FORMAT_EXTENSIBLE: full-width integer FL/FR only.
                constexpr std::array<unsigned char, 16> guid{1,0,0,0,0,0,16,0,128,0,0,170,0,56,155,113};
                if (le16(b) != 0xfffe || length < 40 || !read(pos+24, b+16, 24) ||
                    le16(b+16) < 22 || le16(b+16) > length-18 || le16(b+18) != pcm.bits ||
                    le32(b+20) != 3 || !std::equal(guid.begin(), guid.end(), b+24)) return {};
            }
        } else if (!std::memcmp(b, "data", 4)) {
            if (data_bytes || !length) return {};
            pcm.data_offset = pos + 8;
            data_bytes = length;
        }
        pos = next;
    }
    if (!pcm.bits || !data_bytes || data_bytes % pcm.frame_bytes()) return {};
    pcm.frames = data_bytes / pcm.frame_bytes();
    return pcm;
}

// Convert a complete interleaved chunk. A shape mismatch leaves output intact.
inline bool decode_stereo(unsigned bits, std::span<const unsigned char> bytes,
                          std::span<std::int16_t> pcm) {
    if ((bits != 16 && bits != 24) || pcm.size() % 2) return false;
    const auto stride = bits / 8;
    if (bytes.size() % stride || bytes.size() / stride != pcm.size()) return false;
    const auto *p = bytes.data();
    for (auto &sample : pcm) {
        if (bits == 16) {
            sample = std::bit_cast<std::int16_t>(detail::le16(p));
        } else {
            const auto aligned = (std::uint32_t(p[0]) << 8) | (std::uint32_t(p[1]) << 16) |
                                 (std::uint32_t(p[2]) << 24);
            sample = native_pcm::round_to_s16(std::bit_cast<std::int32_t>(aligned));
        }
        p += stride;
    }
    return true;
}

} // namespace ps2::audio::wave
