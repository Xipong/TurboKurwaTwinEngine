#include "ps2/watched_ram.hpp"
#include "ps2/ee_memory.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>

namespace ps2 {
alignas(64) std::uint8_t g_ram[kRamSize + 64], g_spr[kScratchpadSize];
std::uint8_t g_vu0_code[4096], g_vu0_mem[4096];
bool g_watch_on = true;
unsigned spans{}, stores{}, invalidations{};
void slow_st64(std::uint32_t, std::uint64_t) { throw std::logic_error("unexpected slow store"); }
void watch_span(std::uint32_t at, std::uint32_t n, const char *) {
    if (at != 16 || n != 16 || g_ram[at] != 8) throw std::logic_error("wrong DMA watch range");
    ++spans;
}
void watch_store(std::uint32_t at, const void *, std::uint32_t n, const char *) {
    if (n == 8 && at == 192 + (stores - 1) * 8 && !g_ram[at] && (at == 192 || g_ram[192] == 1)) {
        ++stores;
        return;
    }
    if (at != 24 || n != 4 || g_ram[at] != 8) throw std::logic_error("wrong store watch order");
    ++stores;
}
namespace vu { void code_changed() { ++invalidations; } }
namespace dmac::bus {
std::uint8_t *vu1_window(std::uint32_t, bool) { throw std::logic_error("unmapped VU1"); }
#include "ee/dma_bus.inl"
}
}

#include "ram_transfers.hpp"

int main() {
    using namespace ps2;
    using namespace ps2::dmac::bus;
    std::array<std::uint8_t, 16> q;
    q.fill(8);
    for (auto address : {0x80000010u, 0x11000010u, 0x11004010u}) {
        write_qword(address, q.data(), "test");
        if (std::memcmp(source(address), q.data(), q.size())) return 1;
    }
    if (spans || invalidations != 1 || g_ram[16] != 0) return 2;
    write_qword(0x02000010u, q.data(), "mirror");
    if (spans != 1 || source(16)[0] != 8) return 3;
    ram_detail::mirror_store(24, std::uint32_t{17});
    if (stores != 1 || g_ram[24] != 17) return 4;

    // A graphics FIFO read into scratchpad or VU must never publish a
    // watch on whichever RAM offset shares its low address bits.
    const auto read = [](std::uint8_t *out, std::uint32_t qwc) { std::memset(out, 8, qwc * 16); };
    for (auto *dest : {g_spr, g_vu0_code, g_vu0_mem}) std::memset(dest + 16, 0, q.size());
    for (auto address : {0x80000010u, 0x11000010u, 0x11004010u}) {
        read_image(address, 1, read, watch_span);
        if (std::memcmp(source(address), q.data(), q.size())) return 5;
    }
    if (spans != 1 || invalidations != 2 || g_ram[24] != 17) return 6;
    read_image(16, 1, read, watch_span);
    if (spans != 2 || g_ram[24] != 8) return 7;
    // Split a transfer at the end of each physical mapping.
    read_image(0x80000000u + kScratchpadSize - 16, 2, read, watch_span);
    if (spans != 2 || g_spr[kScratchpadSize - 1] != 8 || g_spr[0] != 8) return 8;
    unsigned split{};
    read_image(kRamSize - 16, 2, read, [&](std::uint32_t at, std::uint32_t n, const char *) {
        if (n != 16 || at != (split ? 0u : kRamSize - 16) || g_ram[at] != 8)
            throw std::logic_error("wrong DMA wrap");
        ++split;
    });
    if (split != 2) return 9;
    unsigned batches{};
    read_image(kRamSize + 64, 4, read, [&](std::uint32_t at, std::uint32_t n, const char *) {
        if (at != 64 || n != 64 || g_ram[127] != 8) throw std::logic_error("wrong DMA mirror");
        ++batches;
    });
    if (batches != 1) return 10;
    // The last mirrored RAM qword precedes VU0 code, not the next RAM qword.
    constexpr auto edge = 0x11000000u, alias = edge & (kRamSize - 1);
    g_ram[alias - 16] = 12;
    g_ram[alias] = 13;
    g_vu0_code[0] = 14;
    if (payload(1, edge - 16, 1) != g_ram + alias - 16) return 11;
    const auto *mixed = payload(1, edge - 16, 2);
    if (mixed[0] != 12 || mixed[16] != 14 || invalidations != 2) return 12;
    // DMA ignores the low four address bits on every bus, including SPR.
    constexpr auto spr_end = 0x80000000u + kScratchpadSize - 1;
    if (source(spr_end) != g_spr + kScratchpadSize - 16 || source(spr_end + 1) != g_spr) return 13;
    q.fill(19);
    write_qword(spr_end, q.data(), "test");
    const auto *wrapped = payload(1, spr_end, 2);
    if (std::memcmp(wrapped, q.data(), q.size()) || wrapped[16] != 8 || spans != 2) return 14;
    Cpu c{};
    c.r[29].w[0] = 192;
    c.r[16].d[0] = 1;
    c.r[17].d[0] = 2;
    store_gprs64<16, 17>(c, 29, 0);
    if (stores != 3 || g_ram[200] != 2) return 15;
    g_watch_on = false;
    store_gprs64<17, 16>(c, 29, 0);
    if (stores != 3 || g_ram[192] != 2 || g_ram[200] != 1) return 16;
    return check_ram_transfers();
}
