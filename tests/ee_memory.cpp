#include <cstdint>
#include <array>

namespace ps2::ram_policy {
unsigned writes{};
inline void written(std::uint32_t, unsigned) { ++writes; }
inline bool observes_copy(std::uint32_t, std::uint32_t) { return true; }
inline bool group_ram_writes(std::uint32_t, std::uint32_t) { return false; }
}
#include "ps2/deferred_ram.hpp"
#include "ps2/ee_memory.hpp"
#define PS2_RAM_FUNCTION inline
#include "ps2/deferred_transfers.inl"
#undef PS2_RAM_FUNCTION

namespace ps2 {
alignas(64) std::uint8_t g_ram[kRamSize + 64], g_spr[kScratchpadSize];
std::uint32_t slow_ld32(std::uint32_t) { throw std::logic_error("unexpected slow load"); }
void slow_st32(std::uint32_t, std::uint32_t) { throw std::logic_error("unexpected slow store"); }
std::uint64_t slow_ld64(std::uint32_t) { throw std::logic_error("unexpected slow load"); }
void slow_st64(std::uint32_t, std::uint64_t) { throw std::logic_error("unexpected slow store"); }

struct Producer : DeviceRamBytes {
    mutable unsigned reads{};
    bool readable() const override { return true; }
    void copy(std::size_t extent, std::size_t offset, std::span<std::uint8_t> out) const override {
        if (offset + out.size() > extent) throw std::out_of_range("producer range");
        ++reads;
        for (auto &v : out) v = static_cast<std::uint8_t>(++offset);
    }
};
}

#include "ram_transfers.hpp"

int main() {
    using namespace ps2;
    auto device = std::make_shared<Producer>();
    publish_device_ram(32, 12, device);
    st32(36, 0x44332211);
    st32(kScratchpadBase, 7);
    if (device->reads || ram_policy::writes != 2 || ld32(kScratchpadBase) != 7) return 1;
    auto saved = snapshot_deferred_ram_region(32, 12);
    if (!saved || !saved->ready() || device->reads) return 2;
    // The overlap must preserve CPU bytes and transfer ownership of the
    // device slices. Neither source can be read before its first consumer.
    copy_to_ram(36, static_cast<const std::uint8_t *>(ram_identity()) + 32, 12);
    if (device->reads || ld32(40) != 0x44332211 || device->reads) return 3;
    if (ld32(36) != 0x04030201 || ld32(44) != 0x0c0b0a09) return 4;
    ram_detail::mirror_store(32, std::uint32_t{123});
    if (ld32(32) != 123 || deferred_ram::pending.load()) return 5;
    constexpr std::array<std::uint8_t, 12> original{1,2,3,4,0x11,0x22,0x33,0x44,9,10,11,12};
    if (!std::ranges::equal(saved->resolve(), original)) return 6;
    Cpu c{};
    c.r[29].w[0] = 128;
    publish_device_ram(128, 24, device);
    const auto reads = device->reads, writes = ram_policy::writes;
    store_gprs64<16, 17>(c, 29, 0);
    if (device->reads != reads || ram_policy::writes != writes + 2) return 7;
    load_gprs64<18, 19>(c, 29, 8);
    if (c.r[18].d[0] || c.r[19].d[0] != 0x1817161514131211ull || device->reads != reads + 1) return 8;
    return check_ram_transfers();
}
