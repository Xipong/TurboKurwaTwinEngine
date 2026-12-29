#pragma once
#include <cstdint>
#include <cstring>

namespace ps2::gif {

// The low word alone is enough to walk a packet. Keep the high word
// (register descriptors) with the streaming decoder across input splits.
struct Tag {
    std::uint64_t bits;

    static Tag read(const std::uint8_t *data) noexcept {
        Tag tag;
        std::memcpy(&tag.bits, data, sizeof(tag.bits));
        return tag;
    }

    constexpr unsigned loops() const noexcept { return bits & 0x7fffu; }
    constexpr bool eop() const noexcept { return (bits >> 15) & 1u; }
    constexpr bool pre() const noexcept { return (bits >> 46) & 1u; }
    constexpr unsigned prim() const noexcept { return (bits >> 47) & 0x7ffu; }
    constexpr unsigned mode() const noexcept { return (bits >> 58) & 3u; }
    constexpr unsigned nreg() const noexcept {
        const auto n = unsigned(bits >> 60);
        return n ? n : 16u;
    }

    // Count register writes before REGLIST padding, or image qwords.
    constexpr unsigned values() const noexcept { return loops() * (mode() < 2 ? nreg() : 1u); }
    constexpr unsigned body_qwords() const noexcept {
        return mode() == 1 ? (values() + 1) / 2 : values();
    }
};

constexpr unsigned descriptor(std::uint64_t regs, unsigned lane) noexcept {
    return (regs >> (lane * 4)) & 15u;
}

} // namespace ps2::gif
