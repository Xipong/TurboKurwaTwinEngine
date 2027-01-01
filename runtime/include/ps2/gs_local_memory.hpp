#pragma once

#include "ps2/gs_types.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

namespace ps2::gs {

static_assert(std::endian::native == std::endian::little);

// FIFO state crosses packet and checkpoint boundaries. In particular, a
// 24-bit pixel may still have bytes to deliver after the final row.
struct Transfer {
    bool active = false;
    std::uint32_t x = 0, y = 0;
    std::uint8_t carry[3]{}, carried = 0;

    void advance(std::uint32_t width, std::uint32_t height) {
        if (++x >= width) {
            x = 0;
            if (++y >= height) active = false;
        }
    }
};
static_assert(sizeof(Transfer) == 16 && offsetof(Transfer, carry) == 12);

// Render-owned GS storage. The producer owns its registers and chooses
// when to synchronize a native surface with this image.
class LocalMemory {
    alignas(64) std::uint8_t memory_[kMemorySize]{};
    // Advance on observation, including in the middle of a GIF transfer.
    std::array<std::uint64_t, kMemorySize / kPageBytes> page_writes_{};
    std::uint64_t write_interval_ = 1;

    inline static std::uint32_t off32[32][64], offz32[32][64];
    inline static std::uint32_t off16[64][64], off16s[64][64], offz16[64][64], offz16s[64][64];
    inline static std::uint32_t off8[64][128], off4[128][128];

    static constexpr int kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23}, {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
    static constexpr int kBlockZ32[4][8] = {{24, 25, 28, 29, 8, 9, 12, 13}, {26, 27, 30, 31, 10, 11, 14, 15}, {16, 17, 20, 21, 0, 1, 4, 5}, {18, 19, 22, 23, 2, 3, 6, 7}};
    static constexpr int kColumn32[2][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}};
    static constexpr int kBlock16[8][4] = {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15}, {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
    static constexpr int kBlock16S[8][4] = {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27}, {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
    static constexpr int kBlockZ16[8][4] = {{24, 26, 16, 18}, {25, 27, 17, 19}, {28, 30, 20, 22}, {29, 31, 21, 23}, {8, 10, 0, 2}, {9, 11, 1, 3}, {12, 14, 4, 6}, {13, 15, 5, 7}};
    static constexpr int kBlockZ16S[8][4] = {{24, 26, 8, 10}, {25, 27, 9, 11}, {16, 18, 0, 2}, {17, 19, 1, 3}, {28, 30, 12, 14}, {29, 31, 13, 15}, {20, 22, 4, 6}, {21, 23, 5, 7}};
    static constexpr int kColumn16[2][16] = {{0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27}, {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31}};
    static constexpr int kColumnWord[2][2][8] = {{{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}}, {{8, 9, 12, 13, 0, 1, 4, 5}, {10, 11, 14, 15, 2, 3, 6, 7}}};

    static void build_tables() {
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 64; ++x) {
                const int column = (y & 7) / 2, cy = y & 1, cx = x & 7;
                off32[y][x] = static_cast<std::uint32_t>(kBlock32[y / 8][x / 8] * 256 + column * 64 + kColumn32[cy][cx] * 4);
                offz32[y][x] = static_cast<std::uint32_t>(kBlockZ32[y / 8][x / 8] * 256 + column * 64 + kColumn32[cy][cx] * 4);
            }
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const int column = (y & 7) / 2, cy = y & 1, cx = x & 15;
                const int inner = column * 64 + kColumn16[cy][cx] * 2;
                off16[y][x] = static_cast<std::uint32_t>(kBlock16[y / 8][x / 16] * 256 + inner);
                off16s[y][x] = static_cast<std::uint32_t>(kBlock16S[y / 8][x / 16] * 256 + inner);
                offz16[y][x] = static_cast<std::uint32_t>(kBlockZ16[y / 8][x / 16] * 256 + inner);
                offz16s[y][x] = static_cast<std::uint32_t>(kBlockZ16S[y / 8][x / 16] * 256 + inner);
            }
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 128; ++x) {
                const int block = kBlock32[(y / 16) & 3][(x / 16) & 7];
                int wx = x % 16, wy = y % 16;
                const int column = wy / 4;
                wy %= 4;
                std::uint32_t table = static_cast<std::uint32_t>((wy & 2) >> 1);
                const std::uint32_t byte = static_cast<std::uint32_t>(((wx & 8) >> 2) + ((wy & 2) >> 1));
                table ^= static_cast<std::uint32_t>((y / 4) & 1);
                off8[y][x] = static_cast<std::uint32_t>(block * 256 + column * 64 + kColumnWord[table][wy & 1][wx & 7] * 4) + byte;
            }
        for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 128; ++x) {
                const int block = kBlock16[(y / 16) & 7][(x / 32) & 3];
                int wx = x % 32, wy = y % 16;
                const int column = wy / 4;
                wy %= 4;
                const std::uint32_t shift = static_cast<std::uint32_t>((wx & 0x18) + ((wy & 2) << 1));
                const std::uint32_t nibble = shift / 4;
                std::uint32_t table = static_cast<std::uint32_t>((wy & 2) >> 1);
                table ^= static_cast<std::uint32_t>(column & 1);
                off4[y][x] = static_cast<std::uint32_t>((column * 64 + block * 256 + kColumnWord[table][wy & 1][wx & 7] * 4) * 2) + nibble;
            }
    }

    static std::uint32_t wrap(std::uint32_t a) { return a & (kMemorySize - 1); }

    template <typename T>
    T get(std::uint32_t a) const {
        T v;
        std::memcpy(&v, memory_ + wrap(a), sizeof v);
        return v;
    }

    template <typename T>
    void put(std::uint32_t a, T v) {
        // Swizzled 1/2/4-byte stores are naturally aligned, even for masked
        // pixels. Host uploads, local moves and surface readbacks all end here.
        const auto offset = wrap(a);
        std::memcpy(memory_ + offset, &v, sizeof v);
        page_writes_[offset / kPageBytes] = write_interval_;
    }

    static std::uint32_t page_address(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t pw, std::uint32_t ph) {
        const std::uint32_t per_row = std::max<std::uint32_t>(1, bw * 64 / pw);
        return bp * 256 + ((x / pw) + (y / ph) * per_row) * kPageBytes;
    }

    // A TBP is only block-aligned. Clip both partial pages and split at
    // the physical wrap, keeping snapshot offsets linear across that split.
    bool visit_dirty(std::uint32_t offset, std::size_t bytes, std::uint64_t stamp, auto visit) const {
        if (!bytes || offset >= kMemorySize || bytes > kMemorySize) return false;
        const auto part = [&](std::uint32_t begin, std::uint32_t end, std::uint32_t logical) {
            if (!stamp || stamp >= write_interval_) return visit(begin, logical, end - begin);
            const auto limit = (end + kPageBytes - 1) / kPageBytes;
            auto page = begin / kPageBytes;
            while (page < limit) {
                if (page_writes_[page] <= stamp) {
                    ++page;
                    continue;
                }
                const auto first = std::max(begin, page * kPageBytes);
                do { ++page; } while (page < limit && page_writes_[page] > stamp);
                const auto last = std::min(end, page * kPageBytes);
                if (!visit(first, logical + first - begin, last - first)) return false;
            }
            return true;
        };
        const auto count = static_cast<std::uint32_t>(bytes);
        const auto head = std::min(count, kMemorySize - offset);
        return part(offset, offset + head, 0) && (head == count || part(0, count - head, head));
    }

public:
    // Dispatch once per fragment. A constant format inside the loop removes
    // both pixel-width branches and the address switch from each iteration.
    static void visit_format(std::uint32_t psm, auto visit) {
        switch (psm) {
        case PSMCT32: return visit.template operator()<PSMCT32, 32>();
        case PSMCT24: return visit.template operator()<PSMCT24, 24>();
        case PSMCT16: return visit.template operator()<PSMCT16, 16>();
        case PSMCT16S: return visit.template operator()<PSMCT16S, 16>();
        case PSMT8: return visit.template operator()<PSMT8, 8>();
        case PSMT4: return visit.template operator()<PSMT4, 4>();
        case PSMT8H: return visit.template operator()<PSMT8H, 8>();
        case PSMT4HL: return visit.template operator()<PSMT4HL, 4>();
        case PSMT4HH: return visit.template operator()<PSMT4HH, 4>();
        case PSMZ32: return visit.template operator()<PSMZ32, 32>();
        case PSMZ24: return visit.template operator()<PSMZ24, 24>();
        case PSMZ16: return visit.template operator()<PSMZ16, 16>();
        case PSMZ16S: return visit.template operator()<PSMZ16S, 16>();
        default: throw std::invalid_argument("unsupported GS transfer PSM");
        }
    }

    struct ByteRange { std::uint32_t offset,bytes; };
    // High-index formats use the upper bits of a 32-bit page. Calculate
    // both endpoints before wrapping, so an atlas crop can start past 4 MiB.
    static ByteRange surface_range(unsigned psm,unsigned bp,unsigned bw,unsigned x0,unsigned y0,unsigned x1,unsigned y1) {
        const auto pw=psm==PSMT4 || psm==PSMT8 ? 128u : 64u;
        const auto ph=psm==PSMT4 ? 128u :
            psm==PSMT8 || psm==PSMCT16 || psm==PSMCT16S || psm==PSMZ16 || psm==PSMZ16S ? 64u : 32u;
        const auto first=page_address(bp,bw,x0,y0,pw,ph);
        const auto last=page_address(bp,bw,x1,y1,pw,ph);
        return {wrap(first),std::min(kMemorySize,last-first+kPageBytes)};
    }

    static void initialize() {
        static const bool built = (build_tables(), true);
        (void)built;
    }
    LocalMemory() { initialize(); }
    LocalMemory(const LocalMemory &) = delete;
    LocalMemory &operator=(const LocalMemory &) = delete;

    const std::uint8_t *data() const { return memory_; }
    void clear() {
        std::memset(memory_, 0, sizeof memory_);
        page_writes_.fill(write_interval_);
    }
    // A restore replaces all bytes. Page stamps belong to live observers,
    // so they are invalidated instead of becoming part of the checkpoint.
    void checkpoint(auto &stream) {
        stream.bytes(memory_, kMemorySize);
        if (stream.loading()) page_writes_.fill(write_interval_);
    }

    std::uint64_t observe_memory() {
        // Never recycle a live stamp. At saturation fall back to exact checks.
        return write_interval_ == UINT64_MAX ? 0 : write_interval_++;
    }

    bool memory_unchanged(std::uint32_t offset, std::uint32_t bytes, std::uint64_t stamp) const {
        return visit_dirty(offset, bytes, stamp, [](auto, auto, auto) { return false; });
    }

    struct SnapshotMatch {
        bool equal;
        std::size_t compared; // Sum of requested memcmp lengths, including an early mismatch.
    };

    // A stamp certifies the exact bytes saved at that observation. Zero
    // requests a full comparison. Identical reuploads remain cache hits.
    [[nodiscard]] SnapshotMatch compare_snapshot(std::uint32_t offset, std::span<const std::uint8_t> saved,
                                                 std::uint64_t stamp) const {
        std::size_t compared = 0;
        const auto equal = visit_dirty(offset, saved.size(), stamp, [&](auto first, auto logical, auto count) {
            compared += count;
            return std::memcmp(memory_ + first, saved.data() + logical, count) == 0;
        });
        return {equal, compared};
    }

    std::uint32_t read_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) const {
        switch (psm) {
        case PSMCT32: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63]);
        case PSMCT24: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63]) & 0xFFFFFFu;
        case PSMZ32: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + offz32[y & 31][x & 63]);
        case PSMZ24: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + offz32[y & 31][x & 63]) & 0xFFFFFFu;
        case PSMCT16: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + off16[y & 63][x & 63]);
        case PSMCT16S: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + off16s[y & 63][x & 63]);
        case PSMZ16: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + offz16[y & 63][x & 63]);
        case PSMZ16S: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + offz16s[y & 63][x & 63]);
        case PSMT8: return get<std::uint8_t>(page_address(bp, bw, x, y, 128, 64) + off8[y & 63][x & 127]);
        case PSMT4: {
            const std::uint32_t n = off4[y & 127][x & 127];
            const std::uint8_t b = get<std::uint8_t>(page_address(bp, bw, x, y, 128, 128) + n / 2);
            return (n & 1u) ? b >> 4 : b & 15u;
        }
        case PSMT8H: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63]) >> 24;
        case PSMT4HL: return (get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63]) >> 24) & 15u;
        case PSMT4HH: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63]) >> 28;
        default: throw std::invalid_argument("unsupported GS source PSM");
        }
    }

    void write_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t value) {
        switch (psm) {
        case PSMCT32: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63], value); break;
        case PSMZ32: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + offz32[y & 31][x & 63], value); break;
        case PSMCT24: {
            const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63];
            put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xFF000000u) | (value & 0xFFFFFFu));
            break;
        }
        case PSMZ24: {
            const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + offz32[y & 31][x & 63];
            put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xFF000000u) | (value & 0xFFFFFFu));
            break;
        }
        case PSMCT16: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + off16[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
        case PSMCT16S: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + off16s[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
        case PSMZ16: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + offz16[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
        case PSMZ16S: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + offz16s[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
        case PSMT8: put<std::uint8_t>(page_address(bp, bw, x, y, 128, 64) + off8[y & 63][x & 127], static_cast<std::uint8_t>(value)); break;
        case PSMT4: {
            const std::uint32_t n = off4[y & 127][x & 127];
            const std::uint32_t a = page_address(bp, bw, x, y, 128, 128) + n / 2;
            std::uint8_t b = get<std::uint8_t>(a);
            b = (n & 1u) ? static_cast<std::uint8_t>((b & 0x0Fu) | ((value & 15u) << 4)) : static_cast<std::uint8_t>((b & 0xF0u) | (value & 15u));
            put<std::uint8_t>(a, b);
            break;
        }
        case PSMT8H: {
            const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63];
            put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0x00FFFFFFu) | (value << 24));
            break;
        }
        case PSMT4HL: {
            const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63];
            put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xF0FFFFFFu) | ((value & 15u) << 24));
            break;
        }
        case PSMT4HH: {
            const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + off32[y & 31][x & 63];
            put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0x0FFFFFFFu) | ((value & 15u) << 28));
            break;
        }
        default: throw std::invalid_argument("unsupported GS destination PSM");
        }
    }

    void load_clut(std::uint64_t tex0, std::uint32_t texclut, std::uint32_t (&clut)[512],
                   std::uint32_t (&cbp_cache)[2]) const {
        const std::uint32_t cld = static_cast<std::uint32_t>(tex0 >> 61) & 7u;
        const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu;
        if (!cld || cld > 5) return;
        const auto [first,count] = clut_range(tex0);
        if (!count) return;
        if (cld >= 2) {
            auto &slot = cbp_cache[cld & 1u];
            if (cld >= 4 && slot == cbp) return;
            slot = cbp;
        }
        const std::uint32_t psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu;
        const std::uint32_t cpsm = static_cast<std::uint32_t>(tex0 >> 51) & 0xFu;
        const std::uint32_t csm = static_cast<std::uint32_t>(tex0 >> 55) & 1u;
        const bool eight = is_eight(psm);
        const std::uint32_t entries = eight ? 256u : 16u;
        const std::uint32_t cbw = csm ? texclut & 0x3Fu : 1u;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t x, y;
            if (csm) {
                x = ((texclut >> 6) & 0x3Fu) * 16 + i;
                y = (texclut >> 12) & 0x3FFu;
            } else {
                const auto pos = csm1_position(i + (entries-count),eight);
                x = pos.x;
                y = pos.y;
            }
            clut[(first+i)&511u] = read_pixel(cpsm, cbp, cbw, x, y);
        }
    }

private:
    // Decode the transfer registers once per incoming fragment. BITBLTBUF
    // and TRXPOS encode the source and destination in corresponding halves.
    struct Endpoint {
        std::uint32_t bp, bw, psm, x, y;
        Endpoint(std::uint32_t buffer, std::uint32_t position)
            : bp(buffer & 0x3fffu), bw((buffer >> 16) & 63u), psm((buffer >> 24) & 63u),
              x(position & 0x7ffu), y((position >> 16) & 0x7ffu) {}
    };

    // A full page maps its pixels bijectively to the byte/halfword/word
    // (or nibble) lanes of 8 KiB. For equal layouts the destination swizzle
    // cancels the source unswizzle, so the transfer is a physical translation.
    bool copy_page_run(const auto &regs) {
        if ((regs.trxpos >> 59) & 3u) return false;
        const Endpoint src(std::uint32_t(regs.bitbltbuf), std::uint32_t(regs.trxpos));
        const Endpoint dst(std::uint32_t(regs.bitbltbuf >> 32), std::uint32_t(regs.trxpos >> 32));
        if (src.psm != dst.psm) return false;
        const auto width = std::uint32_t(regs.trxreg) & 0xfffu;
        const auto height = std::uint32_t(regs.trxreg >> 32) & 0xfffu;
        if (!width || !height) return false;
        unsigned pw = 64, ph = 32;
        switch (src.psm) {
        case PSMCT32: case PSMZ32: break;
        case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: ph = 64; break;
        case PSMT8: pw = 128; ph = 64; break;
        case PSMT4: pw = ph = 128; break;
        default: return false; // masked formats must preserve other destination lanes
        }
        if (((src.x | dst.x | width) & (pw - 1)) || ((src.y | dst.y | height) & (ph - 1)) ||
            std::max(src.x, dst.x) + width > 2048 || std::max(src.y, dst.y) + height > 2048)
            return false;
        const unsigned columns = width / pw, rows = height / ph;
        const auto pitch = [pw](unsigned bw) { return std::max(1u, bw * 64 / pw); };
        if (rows > 1 && (pitch(src.bw) != columns || pitch(dst.bw) != columns)) return false;
        const auto start = [pw, ph](const Endpoint &e) {
            return wrap(page_address(e.bp, e.bw, e.x, e.y, pw, ph));
        };
        const auto from = start(src), to = start(dst), bytes = columns * rows * kPageBytes;
        if (bytes > kMemorySize - std::max(from, to)) return false;

        // memmove preserves the scalar path's snapshot-before-write semantics
        // even at a block-aligned overlap. Stamp every touched physical page,
        // including both ends of a run beginning at a non-page-aligned TBP.
        std::memmove(memory_ + to, memory_ + from, bytes);
        std::fill(page_writes_.begin() + to / kPageBytes,
                  page_writes_.begin() + (to + bytes + kPageBytes - 1) / kPageBytes, write_interval_);
        return true;
    }

    void local_copy(const auto &regs) {
        const Endpoint src(std::uint32_t(regs.bitbltbuf), std::uint32_t(regs.trxpos));
        const Endpoint dst(std::uint32_t(regs.bitbltbuf >> 32), std::uint32_t(regs.trxpos >> 32));
        const auto dir = std::uint32_t(regs.trxpos >> 59) & 3u;
        const auto width = std::uint32_t(regs.trxreg) & 0xfffu;
        const auto height = std::uint32_t(regs.trxreg >> 32) & 0xfffu;
        // The regions may overlap. Snapshot every source before writing.
        std::vector<std::uint32_t> pixels(std::size_t(width) * height);
        for (std::uint32_t y = 0; y < height; ++y)
            for (std::uint32_t x = 0; x < width; ++x)
                pixels[y * width + x] = read_pixel(src.psm, src.bp, src.bw, (src.x + x) & 0x7ffu, (src.y + y) & 0x7ffu);
        for (std::uint32_t y = 0; y < height; ++y) {
            const auto sy = (dir & 2u) ? height - 1 - y : y;
            for (std::uint32_t x = 0; x < width; ++x) {
                const auto sx = (dir & 1u) ? width - 1 - x : x;
                write_pixel(dst.psm, dst.bp, dst.bw, (dst.x + x) & 0x7ffu, (dst.y + y) & 0x7ffu, pixels[sy * width + sx]);
            }
        }
    }

public:
    void begin(Transfer &cursor, const auto &regs, auto download, auto upload) {
        cursor = {};
        if (!(regs.trxreg & 0xfffu) || !((regs.trxreg >> 32) & 0xfffu)) return;
        const auto direction = regs.trxdir & 3u;
        if (direction < 2) cursor.active = true;
        else if (direction == 2) {
            download();
            if (!copy_page_run(regs)) local_copy(regs);
            upload();
        }
    }

    void feed_image(Transfer &cursor, const auto &regs, const std::uint8_t *data,
                    std::size_t bytes, auto upload) {
        if (!cursor.active || (regs.trxdir & 3u) != 0 || !bytes) return;
        const Endpoint dst(std::uint32_t(regs.bitbltbuf >> 32), std::uint32_t(regs.trxpos >> 32));
        const auto width = std::uint32_t(regs.trxreg) & 0xfffu;
        const auto height = std::uint32_t(regs.trxreg >> 32) & 0xfffu;
        if (!width) return;
        visit_format(dst.psm, [&]<Psm format, unsigned bits> {
            const auto emit = [&](std::uint32_t value) {
                write_pixel(format, dst.bp, dst.bw, (dst.x + cursor.x) & 0x7ffu, (dst.y + cursor.y) & 0x7ffu, value);
                cursor.advance(width, height);
                if (!cursor.active) upload();
            };
            if constexpr (bits == 24) {
                for (std::size_t i = 0; i < bytes && cursor.active; ++i) {
                    cursor.carry[cursor.carried++] = data[i];
                    if (cursor.carried == 3) {
                        emit(cursor.carry[0] | (cursor.carry[1] << 8) | (cursor.carry[2] << 16));
                        cursor.carried = 0;
                    }
                }
                return;
            }
            for (std::size_t bit = 0; bit + bits <= bytes * 8 && cursor.active; bit += bits) {
                std::uint32_t v = 0;
                if constexpr (bits == 4) v = (data[bit / 8] >> (bit & 4)) & 15u;
                else std::memcpy(&v, data + bit / 8, bits / 8);
                emit(v);
            }
        });
    }

    void read_fifo(Transfer &cursor, const auto &regs, std::uint8_t *data,
                   std::uint32_t qwords, auto download) const {
        const auto bytes = std::size_t(qwords) * 16;
        if (!qwords) return;
        std::memset(data, 0, bytes);
        if ((regs.trxdir & 3u) != 1 || (!cursor.active && !cursor.carried)) return;
        // Snapshot once for the whole transfer, including trailing carry.
        if (!cursor.x && !cursor.y) download();
        const Endpoint src(std::uint32_t(regs.bitbltbuf), std::uint32_t(regs.trxpos));
        const auto width = std::uint32_t(regs.trxreg) & 0xfffu;
        const auto height = std::uint32_t(regs.trxreg >> 32) & 0xfffu;
        visit_format(src.psm, [&]<Psm format, unsigned bits> {
            const auto next = [&] {
                const auto v = read_pixel(format, src.bp, src.bw, (src.x + cursor.x) & 0x7ffu, (src.y + cursor.y) & 0x7ffu);
                cursor.advance(width, height);
                return v;
            };
            if constexpr (bits == 24) {
                std::size_t i = 0;
                for (; i < bytes && (cursor.active || cursor.carried); ++i) {
                    if (!cursor.carried) {
                        const std::uint32_t v = next();
                        cursor.carry[0] = static_cast<std::uint8_t>(v);
                        cursor.carry[1] = static_cast<std::uint8_t>(v >> 8);
                        cursor.carry[2] = static_cast<std::uint8_t>(v >> 16);
                        cursor.carried = 3;
                    }
                    data[i] = cursor.carry[3 - cursor.carried--];
                }
                return;
            }
            std::size_t bit = 0;
            for (; bit + bits <= bytes * 8 && cursor.active; bit += bits) {
                const std::uint32_t v = next();
                if constexpr (bits == 4) data[bit / 8] |= static_cast<std::uint8_t>((v & 15u) << (bit & 4));
                else std::memcpy(data + bit / 8, &v, bits / 8);
            }
        });
    }
};

} // namespace ps2::gs
