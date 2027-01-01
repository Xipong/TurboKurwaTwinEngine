// Real SETIQ/BDEC and FIFO entry points. Only the absent adapter's host
// scheduler, DMA and interrupt callbacks are stubbed. Coefficient parsing,
// mismatch control, inverse transform and field/frame output are production.
#include "ipu/ipu.hpp"
#include "ipu/idct.hpp"
#include "ipu/tables.hpp"
#include "dmac.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace ps2::dmac {
std::span<const std::uint8_t> ipu_pull(std::size_t) { return {}; }
std::size_t ipu_push_many(const std::uint8_t *, std::size_t) { return 0; }
}
namespace ps2::hw { void intc_raise(unsigned) {} }

namespace {
using Coeff = std::array<int, 64>;
struct Bits {
    std::vector<std::uint8_t> bytes;
    unsigned n{};
    void put(unsigned code, unsigned width) {
        for (unsigned k = width; k--;) {
            if (!(n % 8)) bytes.push_back(0);
            bytes.back() |= ((code >> k) & 1u) << (7 - n % 8);
            ++n;
        }
    }
};

void encode_block(Bits &bits, const Coeff &c, bool chroma, bool mp1, bool alternate) {
    // Zero DC difference, then an escape for each nonzero AC coefficient.
    bits.put(chroma ? 0 : 4, chroma ? 2 : 3);
    int previous = 0;
    const auto *scan = alternate ? ps2::ipu::tables::kAlternate : ps2::ipu::tables::kZigzag;
    for (int k = 1; k < 64; ++k) {
        const int level = c[scan[k]];
        if (!level) continue;
        bits.put(1, 6);
        bits.put(k - previous - 1, 6);
        bits.put(static_cast<unsigned>(level) & (mp1 ? 255u : 4095u), mp1 ? 8 : 12);
        previous = k;
    }
    bits.put(2, 2); // EOB in table zero
}

void need(bool yes, const char *why) { if (!yes) throw std::runtime_error(why); }

void test(bool mp1, bool alternate, bool field) {
    using namespace ps2::ipu;
    // Horizontal, vertical, mixed, and near-axis blocks where MPEG-2
    // mismatch control respectively adds/removes the (7,7) coefficient.
    std::array<Coeff, 6> blocks{};
    blocks[0][1] = 5; blocks[0][2] = -8;
    blocks[1][8] = 7; blocks[1][16] = -4;
    blocks[2][1] = 7; blocks[2][8] = 6; blocks[2][9] = -9; // full low pair, added mismatch
    blocks[3][1] = 8; blocks[3][2] = 2;
    blocks[4][1] = 5; blocks[4][63] = 1;
    blocks[5][8] = -5; blocks[5][63] = 1;
    reset();
    std::array<std::uint8_t, 16> weights;
    weights.fill(8); // qsc=1, linear intra dequantization preserves level
    for (int i = 0; i < 4; ++i) write_fifo(weights.data());
    write32(0x10002000, 0x50000000); // SETIQ
    need(!(read32(0x10002004) & 0x80000000), "SETIQ still busy");
    write32(0x10002010, (mp1 ? 0x800000 : 0) | (alternate ? 0x100000 : 0));
    Bits bits;
    for (int b = 0; b < 6; ++b) encode_block(bits, blocks[b], b >= 4, mp1, alternate);
    bits.bytes.resize((bits.bytes.size() + 31) / 16 * 16);
    for (std::size_t i = 0; i < bits.bytes.size(); i += 16) write_fifo(bits.bytes.data() + i);
    write32(0x10002000, 0x28010000 | (field ? 0x02000000 : 0)); // BDEC
    std::array<std::int16_t, 384> got{}, expected{};
    for (std::size_t i = 0; i < sizeof(got); i += 16)
        read_fifo(reinterpret_cast<std::uint8_t *>(got.data()) + i);
    need(!(read32(0x10002010) & 0x4000), "BDEC bad code");
    need(!(read32(0x10002004) & 0x80000000), "BDEC still busy after complete output");
    // Independently derive final coefficients from the simple IQ matrix.
    // The existing unhinted transform is the exact decoder's reference.
    std::array<std::array<std::int16_t, 64>, 6> decoded{};
    for (int b = 0; b < 6; ++b) {
        Coeff f = blocks[b];
        int sum = 0;
        for (int &x : f) {
            if (mp1 && x && !(x & 1)) x -= x > 0 ? 1 : -1;
            sum += x;
        }
        if (!mp1 && !(sum & 1)) f[63] += f[63] & 1 ? -1 : 1;
        idct(f.data(), decoded[b].data());
    }
    for (int i = 0; i < 8; ++i) {
        const int top = field ? 2 * i : i, bottom = field ? 2 * i + 1 : i + 8;
        std::copy_n(decoded[0].data() + i * 8, 8, expected.data() + top * 16);
        std::copy_n(decoded[1].data() + i * 8, 8, expected.data() + top * 16 + 8);
        std::copy_n(decoded[2].data() + i * 8, 8, expected.data() + bottom * 16);
        std::copy_n(decoded[3].data() + i * 8, 8, expected.data() + bottom * 16 + 8);
    }
    std::copy(decoded[4].begin(), decoded[4].end(), expected.begin() + 256);
    std::copy(decoded[5].begin(), decoded[5].end(), expected.begin() + 320);
    need(got == expected, "BDEC output differs from unhinted transform");
    std::uint64_t hash = 0;
    for (auto v : got) hash = hash * 131 + static_cast<std::uint16_t>(v);
    std::printf("BDEC PASS mp1=%d alt=%d field=%d hash=%016llx\n", mp1, alternate, field,
                static_cast<unsigned long long>(hash));
}
}

int main() {
    for (bool mp1 : {false, true}) for (bool alternate : {false, true}) for (bool field : {false, true})
        test(mp1, alternate, field);
}
