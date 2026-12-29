#include "ps2/watched_ram.hpp"
#include "ps2/ee_memory.hpp"
#include <array>
#include <stdexcept>

namespace ps2 {
alignas(64) std::uint8_t g_ram[kRamSize + 64], g_spr[kScratchpadSize];
std::uint8_t g_vu0_code[4096], g_vu0_mem[4096];
bool g_watch_on = true;
unsigned spans{}, stores{}, invalidations{};
void watch_span(std::uint32_t at, std::uint32_t n, const char *) {
    if (at != 16 || n != 16 || g_ram[at] != 8) throw std::logic_error("wrong DMA watch range");
    ++spans;
}
void watch_store(std::uint32_t at, const void *, std::uint32_t n, const char *) {
    if (at != 24 || n != 4 || g_ram[at] != 8) throw std::logic_error("wrong store watch order");
    ++stores;
}
namespace vu { void code_changed() { ++invalidations; } }
namespace dmac::bus {
std::uint8_t *vu1_window(std::uint32_t, bool) { throw std::logic_error("unmapped VU1"); }
#include "ee/dma_bus.inl"
void write_ram(std::uint32_t at, const std::uint8_t *bytes, std::size_t n, const char *via) {
    copy_to_ram(at, bytes, n, via);
}
}
}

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
}
