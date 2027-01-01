#include <cstdint>
#include <array>

namespace ps2::ram_policy {
unsigned writes{};
inline void written(std::uint32_t, unsigned) { ++writes; }
inline bool observes_copy(std::uint32_t, std::uint32_t) { return true; }
inline std::array<std::uint8_t, 4> watched{};
}
#include "ps2/deferred_ram.hpp"
namespace ps2::ram_policy {
inline bool observes_stores(std::uint32_t at, std::uint32_t bytes) {
    return any_write_page<8>(at, bytes, [](unsigned page) {
        return page < watched.size() && watched[page];
    });
}
}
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

namespace {
static int check_overlay_ownership() {
    using namespace ps2;
    struct Hooks {
        bool admitted{}, prepared{}, retired{};
        bool admit_overlay() const { return admitted; }
        void before_image() { prepared = bool(snapshot_deferred_ram_region(16, 8)); }
        void retire_image() {
            retired = prepared && !snapshot_deferred_ram_region(16, 8) &&
                      snapshot_deferred_ram_region(24, 4) && g_ram[16] == 99;
        }
    } hooks;
    auto device = std::make_shared<Producer>();
    g_ram[16] = 99;
    publish_device_ram(16, 12, device);
    const std::uint8_t code[]{42};
    ee::Region regions[]{{16, code, 8, false}, {24, code, 1, true}};
    std::uint32_t entry = 7;
    auto load = [&](ee::ImageMode mode) { return ee::install_program(ee::Program{16, regions}, entry, hooks, mode); };
    if (load(ee::ImageMode::overlay) || hooks.prepared || entry != 7) return 43;
    hooks.admitted = true;
    regions[1].at = kScratchpadSize;
    if (load(ee::ImageMode::replace) || hooks.prepared || entry != 7 || g_ram[16] != 99) return 44;
    regions[1].at = 24;
    if (!load(ee::ImageMode::overlay) || !hooks.retired || device->reads || ld32(16) != 42 || ld32(20)) return 45;
    if (ld32(24) != 0x0c0b0a09u || device->reads != 1) return 46;
    publish_device_ram(100, 4, device);
    hooks.admitted = false;
    if (!load(ee::ImageMode::replace) || deferred_ram::pending.load() || device->reads != 1 || ld32(100)) return 47;
    return 0;
}

struct FragmentProducer : ps2::DeviceRamBytes {
    std::uint8_t salt{};
    bool available = false;
    mutable unsigned reads{};
    bool readable() const override { return available; }
    std::uint8_t value(std::size_t extent, std::size_t offset) const {
        return static_cast<std::uint8_t>(extent * 31 + offset * 137 + salt);
    }
    void copy(std::size_t extent, std::size_t offset, std::span<std::uint8_t> out) const override {
        if (!available || offset > extent || out.size() > extent-offset)
            throw std::logic_error("fragment receipt range or readiness");
        ++reads;
        for (auto &v : out) v = value(extent, offset++);
    }
};

static int check_fragment_snapshot() {
    using namespace ps2;
    constexpr unsigned src=0x1000, dst=0x2000, alias_src=0x3000, extent=64;
    auto receipt=std::make_shared<FragmentProducer>();
    auto changed=std::make_shared<FragmentProducer>();
    changed->salt=17;
    fill_ram(dst-1,0x55,extent+9);
    publish_device_ram(src,extent,receipt);
    // Reassemble the same immutable bytes by consecutive device-only DMA moves.
    for (unsigned i=0; i<extent; i+=4) move_ram(dst+i,src+i,4);
    auto joined=snapshot_deferred_ram_region(dst+1,extent-2);
    if (!joined || joined->ready() || receipt->reads) return 30;
    auto single=snapshot_deferred_ram_region(src+1,extent-2);
    if (!single || joined->retained_bytes()!=single->retained_bytes()) return 31;
    single.reset();
    // An overlap, CPU hole, or changed receipt must break the proof.
    publish_device_ram(alias_src,extent,changed);
    move_ram(dst+4,alias_src+4,4);
    fill_ram(dst+12,0x6a,4);
    move_ram(dst+16,src+12,4); // source-contiguous across a destination gap
    move_ram(dst+24,dst+20,8); // source offsets 20..27 copied to 24..31
    // Same object but a different extent is still a different publication.
    publish_device_ram(dst+32,8,receipt);
    move_ram(dst+40,src+8,8);
    auto mixed=snapshot_deferred_ram_region(dst-1,extent+2);
    if (!mixed || mixed->ready() || receipt->reads || changed->reads) return 32;
    receipt->available=true;
    if (mixed->ready() || !joined->ready()) return 33;
    changed->available=true;
    if (!mixed->ready()) return 34;
    // The logical RAM map still owns separately observable slices. A scalar
    // read in a neighboring slice cannot materialize the whole joined interval.
    const auto reads=receipt->reads;
    if (ld32(dst) != (std::uint32_t(receipt->value(extent,0))
                 | std::uint32_t(receipt->value(extent,1))<<8
                 | std::uint32_t(receipt->value(extent,2))<<16
                 | std::uint32_t(receipt->value(extent,3))<<24)
        || receipt->reads!=reads+1) return 35;
    std::vector<std::uint8_t> expected(extent+2,0x55);
    for (unsigned i=0;i<extent;++i) {
        auto &v=expected[i+1];
        if (i>=4 && i<8) v=changed->value(extent,i);
        else if (i>=12 && i<16) v=0x6a;
        else if ((i>=16 && i<20) || (i>=24 && i<32)) v=receipt->value(extent,i-4);
        else if (i>=32 && i<40) v=receipt->value(8,i-32);
        else if (i>=40 && i<48) v=receipt->value(extent,i-32);
        else v=receipt->value(extent,i);
    }
    // A snapshot survives subsequent guest changes and release of live owners.
    fill_ram(src,0,extent);
    fill_ram(alias_src,0,extent);
    fill_ram(dst,0,extent+8);
    std::weak_ptr<FragmentProducer> survivor=receipt;
    std::weak_ptr<FragmentProducer> changed_survivor=changed;
    changed.reset();
    std::vector<std::uint8_t> resolved(joined->size());
    const auto before_copy=receipt->reads;
    joined->copy_to(resolved);
    if (receipt->reads!=before_copy+1) return 36;
    for (unsigned i=0;i<resolved.size();++i)
        if (resolved[i]!=receipt->value(extent,i+1)) return 37;
    receipt.reset();
    if (survivor.expired() || changed_survivor.expired()) return 38;
    if (!std::ranges::equal(joined->resolve(),resolved) ||
        !std::ranges::equal(mixed->resolve(),expected) || !survivor.expired() ||
        !changed_survivor.expired()) return 39;

    // Aliasing shared_ptrs may designate one object with distinct owners. Even
    // exact source and destination adjacency must retain both ownership tokens.
    auto owned=std::make_shared<FragmentProducer>();
    owned->available=true;
    auto holder=std::make_shared<std::shared_ptr<FragmentProducer>>(owned);
    std::shared_ptr<const DeviceRamBytes> alias(holder,owned.get());
    std::weak_ptr<const DeviceRamBytes> held_alias=alias;
    publish_device_ram(src,extent,owned);
    publish_device_ram(alias_src,extent,alias);
    move_ram(dst,src,extent/2);
    move_ram(dst+extent/2,alias_src+extent/2,extent/2);
    auto aliased=snapshot_deferred_ram_region(dst,extent);
    fill_ram(src,0,extent);
    fill_ram(alias_src,0,extent);
    fill_ram(dst,0,extent);
    holder.reset();
    alias.reset();
    owned.reset();
    if (!aliased || held_alias.expired()) return 40;
    const auto bytes=aliased->resolve();
    for (unsigned i=0;i<extent;++i)
        if (bytes[i]!=FragmentProducer{}.value(extent,i)) return 41;
    if (!held_alias.expired() || deferred_ram::pending.load()) return 42;
    return 0;
}
}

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
    // A write ending just before a device receipt may group; a watch on
    // only its last page or an overlap by one byte requires scalar stores.
    c.r[29].w[0] = 248;
    publish_device_ram(264, 1, device);
    const auto before = ram_policy::writes;
    store_gprs64<16,17>(c,29,0);
    if (ram_policy::writes != before || device->reads != reads + 1) return 9;
    ram_policy::watched[1] = 1;
    store_gprs64<16,17>(c,29,0);
    if (ram_policy::writes != before + 2) return 10;
    ram_policy::watched[1] = 0;
    store_gprs64<16,17>(c,29,1);
    if (ram_policy::writes != before + 4 || deferred_ram::pending.load() || device->reads != reads + 1) return 11;
    if (const auto failed=check_ram_transfers()) return failed;
    if (const auto failed=check_overlay_ownership()) return failed;
    return check_fragment_snapshot();
}
