#include "ee/boot_image.hpp"
#include "elf.hpp"
#include <array>
#include <cstring>
#include <stdexcept>

// The translator must keep placement for non-code and BSS even though the
// reachability pass cannot translate those bytes. Compare a repeat install
// against the ordinary guest ELF loader, then invalidate the ELF header.
int main() {
    std::array<std::uint8_t, 256> file{};
    std::memcpy(file.data(), "\177ELF\1\1\1", 7);
    auto word = [&](unsigned off, std::uint32_t value) { std::memcpy(file.data()+off, &value, 4); };
    word(16, 2 | (8 << 16)); word(20, 1); word(24, 16); word(28, 52);
    word(40, 52 | (32 << 16)); word(44, 5);
    auto segment = [&](unsigned n, unsigned at, unsigned offset, unsigned size, unsigned total, unsigned flags) {
        const unsigned p = 52 + n * 32;
        word(p, 1); word(p+4, offset); word(p+8, at);
        word(p+16, size); word(p+20, total); word(p+24, flags);
    };
    segment(0, 16, 224, 8, 12, 5);
    segment(1, 0x80000020, 232, 4, 8, 6);
    segment(2, 20, 0, 0, 18, 6);
    segment(3, 0x70003ffc, 236, 2, 4, 6);
    segment(4, 0x10000000, 0, 0, 16, 6);
    word(224, 0x03e00008); word(232, 0x12345678); word(236, 0xaabb);
    const auto image = recomp::Image::load(file);
    const auto layout = image.layout();
    if (image.executable(24) || image.executable(32) || layout.segments.size() != 4) return 1;
    if (layout.bind(std::span(file).first(255))) return 2;
    std::array<std::uint8_t, 64> ram{};
    std::array<std::uint8_t, 16384> spr{};
    std::uint32_t entry = 0;
    auto apply = [&](const auto &source) {
        ram.fill(0xcc); spr.fill(0xdd);
        return ps2::ee::load_image(source, entry, spr, [](auto){},
            [&](auto at, auto count) { std::memset(ram.data()+at, 0, count); },
            [&](auto at, auto from, auto count) { std::memcpy(ram.data()+at, from, count); });
    };
    if (!apply(file) || ram[16]!=8 || ram[32]!=0x78 || ram[39] || ram[40]!=0xcc || spr.back()) return 3;
    const auto reference = ram;
    const auto scratch = spr;
    // A bad destination must be rejected during translation, not at publication.
    segment(3, 0x70003ffd, 236, 2, 4, 6);
    try { recomp::Image::load(file); return 4; } catch (const std::runtime_error &) {}
    std::memset(file.data(), 0, 224);
    const auto bound = layout.bind(file);
    if (!bound) return 5;
    for (int i=0; i<2; ++i) {
        entry=0;
        if (!apply(bound->program()) || entry!=16 || ram!=reference || spr!=scratch) return 6;
    }
}
