#include "ps2/gs_local_memory.hpp"

#include <array>
#include <cstdlib>

namespace {
using namespace ps2::gs;
LocalMemory vram;

struct Registers {
    std::uint64_t bitbltbuf{}, trxpos{}, trxreg{}, trxdir{};
};

void check(bool valid) {
    if (!valid) std::abort();
}

void pixels() {
    // All supported layouts, including depth, signed and high bits. A full
    // page of each format exercises the column, block and page transitions.
    for (const auto psm : {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4,
                           PSMT8H, PSMT4HL, PSMT4HH, PSMZ32, PSMZ24, PSMZ16, PSMZ16S}) {
        const auto mask = psm == PSMCT32 || psm == PSMZ32 ? ~0u :
            psm == PSMCT24 || psm == PSMZ24 ? 0xffffffu :
            psm == PSMT8 || psm == PSMT8H ? 255u :
            psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH ? 15u : 65535u;
        const auto pattern = [](unsigned x, unsigned y) { return (y * 137 + x) * 2654435761u; };
        for (unsigned y = 0; y < 130; ++y)
            for (unsigned x = 0; x < 130; ++x)
                vram.write_pixel(psm, 0x3fff, 6, x, y, pattern(x, y));
        for (unsigned y = 0; y < 130; ++y)
            for (unsigned x = 0; x < 130; ++x)
                check(vram.read_pixel(psm, 0x3fff, 6, x, y) == (pattern(x, y) & mask));
    }
    vram.write_pixel(PSMCT32, 0, 1, 0, 0, 0xaaffff00);
    vram.write_pixel(PSMCT24, 0, 1, 0, 0, 0xff123456);
    check(vram.data()[0] == 0x56 && vram.data()[3] == 0xaa);
    vram.write_pixel(PSMT4HL, 0, 1, 0, 0, 9);
    vram.write_pixel(PSMT4HH, 0, 1, 0, 0, 4);
    check(vram.read_pixel(PSMCT32, 0, 1, 0, 0) == 0x49123456u);
    vram.write_pixel(PSMZ32, 0, 1, 0, 0, 0xcd000001);
    vram.write_pixel(PSMZ24, 0, 1, 0, 0, 2);
    check(vram.read_pixel(PSMCT32, 24, 1, 0, 0) == 0xcd000002u);
    const auto stamp = vram.observe_memory();
    vram.write_pixel(PSMT8H, 0, 1, 0, 0, 7);
    check(!vram.memory_unchanged(kMemorySize - 1, 2, stamp));
    check(vram.memory_unchanged(kMemorySize - 1, 1, stamp));
    check(vram.memory_unchanged(kPageBytes, kPageBytes, stamp));
    vram.clear();
    check(!vram.memory_unchanged(kPageBytes, kPageBytes, stamp));
}

void snapshots() {
    vram.clear();
    constexpr auto page = kPageBytes;
    constexpr auto offset = kMemorySize - page - 256;
    // Tail of page 510, page 511, pages 0 and 1, start of page 2.
    std::vector<std::uint8_t> saved(256 + 3 * page + 16, 0);
    const auto stamp = vram.observe_memory();
    auto compare = [&](bool equal, std::size_t bytes) {
        const auto result = vram.compare_snapshot(offset, saved, stamp);
        check(result.equal == equal && result.compared == bytes);
        check(vram.compare_snapshot(offset, saved, 0).equal == equal);
    };
    compare(true, 0);
    check(vram.compare_snapshot(offset, saved, 0).compared == saved.size());
    check(!vram.compare_snapshot(kMemorySize, saved, stamp).equal);
    check(!vram.compare_snapshot(offset, {}, stamp).equal);

    auto write = [](unsigned base, unsigned word) { vram.write_pixel(PSMCT32, base / 256, 1, 0, 0, word); };
    write(3 * page, 1); // outside the range
    compare(true, 0);
    write(offset - 256, 7); // same physical page, outside the selected bytes
    compare(true, 256);
    write(2 * page + 256, 9);
    compare(true, 256 + 16);
    write(page, 0);
    compare(true, 256 + page + 16);
    write(page, 1);
    compare(false, 256 + page + 16);
    write(page, 0);
    write(0, 0);
    write(kMemorySize - page, 0);
    compare(true, saved.size());
    write(offset, 1);
    compare(false, page + 256); // stop before the physical wrap
    write(offset, 0);
    write(2 * page, 1);
    compare(false, saved.size());

    // A maximum-length snapshot visits its starting page in two pieces.
    std::vector<std::uint8_t> bank(kMemorySize);
    std::rotate_copy(vram.data(), vram.data() + 256, vram.data() + kMemorySize, bank.begin());
    const auto full_stamp = vram.observe_memory();
    write(0, 123);
    const auto changed = vram.compare_snapshot(256, bank, full_stamp);
    check(!changed.equal && changed.compared == page);
    write(0, 0);
    check(vram.compare_snapshot(256, bank, full_stamp).equal);
    struct Restore {
        bool loading() const { return true; }
        void bytes(std::uint8_t *data, std::size_t size) { std::memset(data, 0, size); }
    } restore;
    const auto before_restore = vram.observe_memory();
    vram.checkpoint(restore);
    check(!vram.compare_snapshot(256, bank, before_restore).equal);
}

void transfers() {
    Transfer cursor;
    Registers r{};
    unsigned uploads = 0, downloads = 0;
    auto upload = [&] { ++uploads; };
    auto download = [&] { ++downloads; };
    // Six RGB24 pixels span a FIFO qword in both directions. The read
    // consumes the last source pixel before its two remaining bytes ship.
    r.trxreg = 6 | (1ull << 32);
    r.bitbltbuf = 1ull << 56 | 1ull << 24;
    std::array<std::uint8_t, 32> input{}, output{};
    for (unsigned i = 0; i < 18; ++i) input[i] = std::uint8_t(i + 1);
    vram.begin(cursor, r, download, upload);
    vram.feed_image(cursor, r, input.data(), 16, upload);
    check(cursor.active && cursor.carried == 1 && uploads == 0);
    const auto after_first = vram.observe_memory();
    vram.feed_image(cursor, r, input.data() + 16, 16, upload);
    check(!cursor.active && !cursor.carried && uploads == 1 && !vram.memory_unchanged(0, 64, after_first));
    r.trxdir = 1;
    vram.begin(cursor, r, download, upload);
    vram.read_fifo(cursor, r, output.data(), 1, download);
    check(!cursor.active && cursor.carried == 2);
    vram.read_fifo(cursor, r, output.data() + 16, 1, download);
    check(output == input && downloads == 1 && !cursor.carried);

    r.trxdir = 2;
    r.trxpos = 1ull << 59;
    vram.begin(cursor, r, download, upload);
    check(uploads == 2 && downloads == 2 && vram.read_pixel(PSMCT24, 0, 0, 0, 0) == 0x121110);

    // Partial register programming, disabled direction and zero extents
    // cannot dereference a reserved PSM. An actual invalid upload is refused.
    r.bitbltbuf = ~0ull;
    r.trxdir = 3;
    vram.begin(cursor, r, download, upload);
    vram.feed_image(cursor, r, input.data(), 16, upload);
    r.trxreg = 0;
    r.trxdir = 2;
    vram.begin(cursor, r, download, upload);
    check(uploads == 2 && downloads == 2);
    r.trxdir = 0;
    r.trxreg = 1 | (1ull << 32);
    vram.begin(cursor, r, download, upload);
    bool rejected = false;
    try { vram.feed_image(cursor, r, input.data(), 16, upload); }
    catch (const std::invalid_argument &) { rejected = true; }
    check(rejected && uploads == 2);
}

void palette() {
    std::uint32_t clut[512]{}, cbp[2]{~0u, ~0u};
    vram.write_pixel(PSMCT32, 0, 1, 0, 1, 19);
    const auto tex = (std::uint64_t(PSMT8) << 20) | (4ull << 61);
    vram.load_clut(tex, 0, clut, cbp);
    check(clut[8] == 19);
    vram.write_pixel(PSMCT32, 0, 1, 0, 1, 41);
    vram.load_clut(tex, 0, clut, cbp);
    check(clut[8] == 19); // matching CBP skips the reload
    const auto csm2 = (1ull << 61) | (1ull << 55) | (1ull << 56) | (std::uint64_t(PSMT4) << 20);
    vram.load_clut(csm2, 1 | (1u << 12), clut, cbp);
    check(clut[16] == 41);
    vram.load_clut(15ull << 51, 0, clut, cbp); // CLD=0 ignores an incomplete CPSM
    check(clut[16] == 41);

    // A direct-color material cannot latch a palette or consume the
    // pending indexed load by changing CBP0.
    const auto direct = (2ull << 61) | (768ull << 37) | (std::uint64_t(PSMCT32) << 20);
    const auto slot = cbp[0], saved = clut[8];
    vram.load_clut(direct, 0, clut, cbp);
    check(cbp[0] == slot && clut[8] == saved);

    // Both halves of a 16-bit CLUT survive bank selection without a reload.
    for (const auto cpsm : {PSMCT16, PSMCT16S}) for (const auto psm : {PSMT4, PSMT8}) {
        const auto format = (std::uint64_t(cpsm) << 51) | (std::uint64_t(psm) << 20);
        const auto lower = format | (256ull << 37);
        const auto upper = format | (512ull << 37) | ((psm == PSMT4 ? 31ull : 16ull) << 56);
        const unsigned x = psm == PSMT4 ? 7 : 15, y = psm == PSMT4 ? 1 : 15;
        const unsigned last = psm == PSMT4 ? 15 : 255;
        vram.write_pixel(cpsm, 256, 1, x, y, 0x1234);
        vram.write_pixel(cpsm, 512, 1, x, y, 0xabcd);
        vram.load_clut(lower | (2ull << 61), 0, clut, cbp);
        vram.load_clut(upper | (3ull << 61), 0, clut, cbp);
        check(clut[last] == 0x1234 && clut[511] == 0xabcd);
        vram.write_pixel(cpsm, 256, 1, x, y, 1);
        vram.write_pixel(cpsm, 512, 1, x, y, 2);
        vram.load_clut(upper, 0, clut, cbp);
        vram.load_clut(lower | (4ull << 61), 0, clut, cbp);
        vram.load_clut(upper | (5ull << 61), 0, clut, cbp);
        check(clut[last] == 0x1234 && clut[511] == 0xabcd);
        vram.load_clut(upper | (4ull << 61), 0, clut, cbp);
        vram.load_clut(lower | (5ull << 61), 0, clut, cbp);
        check(clut[last] == 1 && clut[511] == 2);
    }

    // CSM2 uses TEXCLUT's width, horizontal offset in 16s, and row.
    const auto linear = (1ull << 61) | (1ull << 55) | (std::uint64_t(PSMCT16) << 51) |
                        (std::uint64_t(PSMT8) << 20);
    for (unsigned i = 0; i < 256; ++i) vram.write_pixel(PSMCT16, 0, 5, 48+i, 70, 100+i);
    vram.load_clut(linear, 5 | (3u << 6) | (70u << 12), clut, cbp);
    for (unsigned i = 0; i < 256; ++i) check(clut[i] == 100+i);

    // A shifted 32-bit I8 load starts at the same bank in source and latch.
    vram.write_pixel(PSMCT32, 0, 1, 8, 0, 0x12345678);
    vram.write_pixel(PSMCT32, 0, 1, 15, 15, 0x87654321);
    vram.load_clut((1ull << 61) | (1ull << 56) | (std::uint64_t(PSMT8) << 20), 0, clut, cbp);
    check(clut[15] == 115 && clut[16] == 0x12345678 && clut[255] == 0x87654321);
}
} // namespace

int main() {
    pixels();
    snapshots();
    transfers();
    palette();
}
