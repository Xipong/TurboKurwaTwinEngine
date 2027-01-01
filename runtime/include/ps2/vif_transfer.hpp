#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

#if defined(__SSE4_1__)
#include <immintrin.h>
#endif

namespace ps2::vif {

// Both VIFs consume a full block for CYCLE=0. CL=0 with a nonzero WL
// instead fills from ROW/COL without consuming any payload.
struct TransferCycle {
    std::uint32_t cl = 256, wl = 256;

    static constexpr TransferCycle decode(std::uint32_t bits) {
        const auto write = (bits >> 8) & 255u;
        return {(bits & 0xFFFFu) ? bits & 255u : 256u, write ? write : 256u};
    }
    constexpr std::uint32_t encoded() const { return (cl & 255u) | ((wl & 255u) << 8); }
    constexpr bool skipping() const { return cl > wl; }
    constexpr std::uint32_t payload(std::uint32_t num) const {
        return wl > cl ? (num / wl) * cl + std::min(num % wl, cl) : num;
    }
};

// State visible to a VIF UNPACK. Command scheduling, interrupt delivery
// and VU ownership are handled by the device feeding this data path.
struct UnpackState {
    TransferCycle cycle;
    std::uint32_t mode = 0, num = 0, mask = 0;
    std::uint32_t row[4] = {}, col[4] = {};
};

inline std::uint32_t element_bits(std::uint32_t vl) {
    switch (vl) {
    case 0: return 32;
    case 1: return 16;
    case 2: return 8;
    default: return 16;
    }
}

inline std::uint32_t unpack_words(std::uint32_t cmd, const UnpackState &u, std::uint32_t num) {
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const auto data = u.cycle.payload(num);
    const std::uint32_t bits = (vn == 3 && vl == 3) ? 16u : (vn + 1) * element_bits(vl);
    return (data * bits + 31) / 32;
}

#if defined(__SSE4_1__)
// One element of an UNPACK as the four words it becomes in the vector unit's memory: sign or zero extended, a one-component element
// repeated, a two-component element as x y x y, a three-component one with w = 0. Reads exactly the bytes of the element (the last
// element of a command may end the data), so it never looks past them.
template <std::uint32_t Bits, std::uint32_t Components, bool Usn>
__attribute__((always_inline)) inline __m128i unpack_element(const std::uint8_t *p) {
    if constexpr (Bits == 32) {
        if constexpr (Components == 4) {
            return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
        } else if constexpr (Components == 3) {
            std::uint32_t c;
            std::memcpy(&c, p + 8, 4);
            return _mm_insert_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p)), static_cast<int>(c), 2);
        } else if constexpr (Components == 2) {
            return _mm_shuffle_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p)), 0x44);
        } else {
            std::uint32_t a;
            std::memcpy(&a, p, 4);
            return _mm_set1_epi32(static_cast<int>(a));
        }
    } else if constexpr (Bits == 16) {
        if constexpr (Components == 1) {
            std::uint16_t h;
            std::memcpy(&h, p, 2);
            return _mm_set1_epi32(Usn ? static_cast<int>(h) : static_cast<int>(static_cast<std::int16_t>(h)));
        } else {
            __m128i x;
            if constexpr (Components == 4) {
                x = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p));
            } else {
                std::uint32_t a;
                std::memcpy(&a, p, 4);
                x = _mm_cvtsi32_si128(static_cast<int>(a));
                if constexpr (Components == 3) {
                    std::uint16_t c;
                    std::memcpy(&c, p + 4, 2);
                    x = _mm_insert_epi16(x, c, 2);
                }
            }
            const __m128i wide = Usn ? _mm_cvtepu16_epi32(x) : _mm_cvtepi16_epi32(x);
            if constexpr (Components == 2) return _mm_shuffle_epi32(wide, 0x44);
            else return wide;
        }
    } else {
        if constexpr (Components == 1) {
            return _mm_set1_epi32(Usn ? static_cast<int>(p[0]) : static_cast<int>(static_cast<std::int8_t>(p[0])));
        } else {
            std::uint32_t a;
            if constexpr (Components == 4) {
                std::memcpy(&a, p, 4);
            } else if constexpr (Components == 3) {
                std::uint16_t h;
                std::memcpy(&h, p, 2);
                a = h | (static_cast<std::uint32_t>(p[2]) << 16);
            } else {
                std::uint16_t h;
                std::memcpy(&h, p, 2);
                a = h;
            }
            const __m128i x = _mm_cvtsi32_si128(static_cast<int>(a));
            const __m128i wide = Usn ? _mm_cvtepu8_epi32(x) : _mm_cvtepi8_epi32(x);
            if constexpr (Components == 2) return _mm_shuffle_epi32(wide, 0x44);
            else return wide;
        }
    }
}

// STMOD applied to one unpacked element when no lane is masked: mode 1 adds the row registers, mode 2 adds them and keeps the sum
// as the new row, mode 3 keeps the element as the new row (the generic loop below does the same lane by lane).
template <std::uint32_t Mode>
__attribute__((always_inline)) inline __m128i apply_mode(__m128i v, __m128i &row) {
    if constexpr (Mode == 1) {
        return _mm_add_epi32(v, row);
    } else if constexpr (Mode == 2) {
        row = _mm_add_epi32(v, row);
        return row;
    } else {
        if constexpr (Mode == 3) row = v;
        return v;
    }
}

template <std::uint32_t Bits, std::uint32_t Components, bool Usn, std::uint32_t Mode>
void unpack_fast(std::uint8_t *mem, std::uint32_t mask, std::uint32_t addr, std::uint32_t wl, std::uint32_t skip, const std::uint8_t *bytes, std::uint32_t num, std::uint32_t *row_regs) {
    constexpr std::size_t stride = static_cast<std::size_t>(Components) * Bits / 8;
    __m128i row = Mode ? _mm_loadu_si128(reinterpret_cast<const __m128i *>(row_regs)) : _mm_setzero_si128();
    if (skip == 0) {
        for (std::uint32_t n = 0; n < num; ++n)
            _mm_storeu_si128(reinterpret_cast<__m128i *>(mem + static_cast<std::size_t>((addr + n) & mask) * 16), apply_mode<Mode>(unpack_element<Bits, Components, Usn>(bytes + n * stride), row));
    } else {
        std::uint32_t cycle = 0;
        for (std::uint32_t n = 0; n < num; ++n) {
            _mm_storeu_si128(reinterpret_cast<__m128i *>(mem + static_cast<std::size_t>(addr & mask) * 16), apply_mode<Mode>(unpack_element<Bits, Components, Usn>(bytes + n * stride), row));
            ++addr;
            if (++cycle >= wl) {
                addr += skip;
                cycle = 0;
            }
        }
    }
    if constexpr (Mode >= 2) _mm_storeu_si128(reinterpret_cast<__m128i *>(row_regs), row);
}
#else
template <std::uint32_t Bits, std::uint32_t Components, bool Usn, std::uint32_t Mode>
void unpack_fast(std::uint8_t *mem, std::uint32_t mask, std::uint32_t addr, std::uint32_t wl, std::uint32_t skip, const std::uint8_t *bytes, std::uint32_t num, std::uint32_t *row) {
    std::uint32_t cycle = 0;
    for (std::uint32_t n = 0; n < num; ++n) {
        std::uint32_t value[4];
        for (std::uint32_t j = 0; j < Components; ++j) {
            const std::size_t at = static_cast<std::size_t>(n) * Components + j;
            if constexpr (Bits == 32) {
                std::memcpy(&value[j], bytes + at * 4, 4);
            } else if constexpr (Bits == 16) {
                std::uint16_t h;
                std::memcpy(&h, bytes + at * 2, 2);
                value[j] = Usn ? h : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(h)));
            } else {
                value[j] = Usn ? bytes[at] : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(bytes[at])));
            }
        }
        if constexpr (Components == 1) {
            value[1] = value[2] = value[3] = value[0];
        } else if constexpr (Components == 2) {
            value[2] = value[0];
            value[3] = value[1];
        } else if constexpr (Components == 3) {
            value[3] = 0;
        }
        for (std::uint32_t j = 0; j < 4; ++j) {
            if constexpr (Mode == 1) {
                value[j] += row[j];
            } else if constexpr (Mode == 2) {
                value[j] += row[j];
                row[j] = value[j];
            } else if constexpr (Mode == 3) {
                row[j] = value[j];
            }
        }
        std::memcpy(mem + (addr & mask) * 16, value, 16);
        ++addr;
        if (++cycle >= wl) {
            addr += skip;
            cycle = 0;
        }
    }
}

#endif

using FastUnpack = void (*)(std::uint8_t *, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t *, std::uint32_t, std::uint32_t *);

template <std::uint32_t Bits, std::uint32_t Mode>
constexpr FastUnpack fast_pair(std::uint32_t components, bool usn) {
    switch (components) {
    case 1: return usn ? unpack_fast<Bits, 1, true, Mode> : unpack_fast<Bits, 1, false, Mode>;
    case 2: return usn ? unpack_fast<Bits, 2, true, Mode> : unpack_fast<Bits, 2, false, Mode>;
    case 3: return usn ? unpack_fast<Bits, 3, true, Mode> : unpack_fast<Bits, 3, false, Mode>;
    default: return usn ? unpack_fast<Bits, 4, true, Mode> : unpack_fast<Bits, 4, false, Mode>;
    }
}

// [STMOD][VL][VN][USN]; VL 3 (V4-5) is not a fast form, its row repeats the 16-bit one only to fill the table.
template <std::uint32_t Mode>
inline constexpr FastUnpack kFastMode[4][4][2] = {
    {{fast_pair<32, Mode>(1, false), fast_pair<32, Mode>(1, true)}, {fast_pair<32, Mode>(2, false), fast_pair<32, Mode>(2, true)}, {fast_pair<32, Mode>(3, false), fast_pair<32, Mode>(3, true)}, {fast_pair<32, Mode>(4, false), fast_pair<32, Mode>(4, true)}},
    {{fast_pair<16, Mode>(1, false), fast_pair<16, Mode>(1, true)}, {fast_pair<16, Mode>(2, false), fast_pair<16, Mode>(2, true)}, {fast_pair<16, Mode>(3, false), fast_pair<16, Mode>(3, true)}, {fast_pair<16, Mode>(4, false), fast_pair<16, Mode>(4, true)}},
    {{fast_pair<8, Mode>(1, false), fast_pair<8, Mode>(1, true)}, {fast_pair<8, Mode>(2, false), fast_pair<8, Mode>(2, true)}, {fast_pair<8, Mode>(3, false), fast_pair<8, Mode>(3, true)}, {fast_pair<8, Mode>(4, false), fast_pair<8, Mode>(4, true)}},
    {{fast_pair<16, Mode>(1, false), fast_pair<16, Mode>(1, true)}, {fast_pair<16, Mode>(2, false), fast_pair<16, Mode>(2, true)}, {fast_pair<16, Mode>(3, false), fast_pair<16, Mode>(3, true)}, {fast_pair<16, Mode>(4, false), fast_pair<16, Mode>(4, true)}},
};

inline constexpr const FastUnpack (*kFastUnpack[4])[4][2] = {kFastMode<0>, kFastMode<1>, kFastMode<2>, kFastMode<3>};

// Unmasked V4-32 with no gaps and STMOD=0 does not transform the
// incoming quadwords. VIF input is owned by EE DMA, the VU queue, or
// the pending stream, never by VU data memory. NUM is at most 256,
// no larger than either unit's data memory, so there is at most one wrap.
inline void unpack_linear_qwords(std::uint8_t *mem, std::uint32_t wrap, std::uint32_t addr,
                          const std::uint8_t *bytes, std::uint32_t num) {
    const std::uint32_t start = addr & (wrap - 1);
    const std::uint32_t head = std::min(num, wrap - start);
    std::memcpy(mem + start * 16, bytes, head * 16);
    if (head != num) std::memcpy(mem, bytes + head * 16, (num - head) * 16);
}

// In a skipping cycle only the gap is irregular; the WL source
// quadwords themselves are contiguous and untransformed.
inline void unpack_strided_qwords(std::uint8_t *mem, std::uint32_t wrap, std::uint32_t addr,
                           std::uint32_t wl, std::uint32_t cl,
                           const std::uint8_t *bytes, std::uint32_t num) {
    for (; num > wl; num -= wl, bytes += wl * 16, addr += cl)
        unpack_linear_qwords(mem, wrap, addr, bytes, wl);
    unpack_linear_qwords(mem, wrap, addr, bytes, num);
}

// Two RGB5A1 inputs occupy independent 16-bit digits of one VIF word.
// The lane masks remove all bits shifted across their boundary. Transpose
// the four pairs of channel values into two VU quadwords in memory order.
inline void unpack_v45_run(std::uint8_t *dst, const std::uint32_t *data,
                           std::uint32_t first, std::uint32_t count) {
    auto single = [&](std::uint32_t c) {
        const std::uint32_t q[] = {(c << 3) & 248u, (c >> 2) & 248u,
                                   (c >> 7) & 248u, (c >> 8) & 128u};
        std::memcpy(dst, q, sizeof q);
    };
    if (count && (first & 1u)) {
        single(data[first / 2] >> 16);
        ++first; --count; dst += 16;
    }
    data += first / 2;
    for (; count >= 2; count -= 2, dst += 32, ++data) {
        const auto c = *data;
        const auto r = (c << 3) & 0x00f800f8u, g = (c >> 2) & 0x00f800f8u;
        const auto b = (c >> 7) & 0x00f800f8u, a = (c >> 8) & 0x00800080u;
        const std::uint32_t q[] = {r & 255u, g & 255u, b & 255u, a & 255u,
                                   r >> 16, g >> 16, b >> 16, a >> 16};
        std::memcpy(dst, q, sizeof q);
    }
    if (count) single(*data);
}

inline void unpack(std::uint32_t cmd, const std::uint32_t *data, UnpackState &u,
                   std::uint8_t *mem, std::uint32_t wrap, std::uint32_t tops = 0) {
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const bool masked = (cmd >> 28) & 1u;
    const bool usn = (cmd >> 14) & 1u;
    std::uint32_t num = (cmd >> 16) & 0xFFu;
    if (!num) num = 256;
    std::uint32_t addr = cmd & 0x3FFu;
    if ((cmd >> 15) & 1u) addr += tops;
    const auto [cl, wl] = u.cycle;
    // A non-filling, unmasked mode-zero V4-5 span has no row dependency.
    // Peel the wrap before pairing source elements; neither an odd wrap nor
    // the padding halfword of an odd NUM may become a destination vector.
    if (vn == 3 && vl == 3 && !masked && u.mode == 0 &&
        cl >= wl && (cl == wl || num <= wl)) {
        const auto start = addr % wrap, head = std::min(num, wrap - start);
        unpack_v45_run(mem + start * 16, data, 0, head);
        if (head != num) unpack_v45_run(mem, data, head, num - head);
        u.num = 0;
        return;
    }
    const std::uint32_t components = vn + 1;
    const std::uint32_t bits = element_bits(vl);
    std::size_t bit_pos = 0;
    auto read_element = [&]() -> std::uint32_t {
        const std::size_t word = bit_pos / 32, shift = bit_pos % 32;
        std::uint32_t raw = data[word] >> shift;
        if (bits < 32) raw &= (1u << bits) - 1u;
        bit_pos += bits;
        if (bits == 16) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(raw)));
        if (bits == 8) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(raw)));
        return raw;
    };
    std::uint32_t cycle = 0;
    if (!masked && !(wl > cl) && !(vn == 3 && vl == 3)) {
        const auto *bytes = reinterpret_cast<const std::uint8_t *>(data);
        if (vn == 3 && vl == 0 && u.mode == 0 && (cl == wl || (num >= 8 && num <= wl)))
            unpack_linear_qwords(mem, wrap, addr, bytes, num);
        else if (vn == 3 && vl == 0 && u.mode == 0 && wl >= 8 && num > wl)
            unpack_strided_qwords(mem, wrap, addr, wl, cl, bytes, num);
        else
            kFastUnpack[u.mode][vl][vn][usn ? 1 : 0](mem, wrap - 1, addr, wl, cl - wl, bytes, num, u.row);
        u.num = 0;
        return;
    }
    for (std::uint32_t n = 0; n < num; ++n) {
        const bool fill = wl > cl && cycle >= cl;
        std::uint32_t value[4] = {0, 0, 0, 0};
        if (!fill) {
            if (vn == 3 && vl == 3) {
                const std::uint32_t c = read_element() & 0xFFFFu;
                value[0] = (c & 0x1Fu) << 3;
                value[1] = ((c >> 5) & 0x1Fu) << 3;
                value[2] = ((c >> 10) & 0x1Fu) << 3;
                value[3] = ((c >> 15) & 1u) << 7;
            } else {
                for (std::uint32_t j = 0; j < components; ++j) value[j] = read_element();
                if (components == 1) value[1] = value[2] = value[3] = value[0];
                else if (components == 2) { value[2] = value[0]; value[3] = value[1]; }
            }
        }
        std::uint8_t *q = mem + (addr % wrap) * 16;
        const std::uint32_t mrow = std::min<std::uint32_t>(cycle, 3u);
        for (std::uint32_t j = 0; j < 4; ++j) {
            std::uint32_t m = masked ? (u.mask >> ((mrow * 4 + j) * 2)) & 3u : 0u;
            if (fill && m == 0) m = 1;
            std::uint32_t out;
            if (m == 3) continue;
            if (m == 1) out = u.row[j];
            else if (m == 2) out = u.col[mrow];
            else if (u.mode == 1) out = value[j] + u.row[j];
            else if (u.mode == 2) { out = value[j] + u.row[j]; u.row[j] = out; }
            else if (u.mode == 3) { out = value[j]; u.row[j] = out; }
            else out = value[j];
            std::memcpy(q + j * 4, &out, 4);
        }
        ++addr;
        ++cycle;
        if (cl >= wl) {
            if (cycle >= wl) {
                addr += cl - wl;
                cycle = 0;
            }
        } else if (cycle >= wl) {
            cycle = 0;
        }
    }
    u.num = 0;
}

// Inspection, FIFO sizing and execution all see the same header. The I bit
// is independent of the operation, and DIRECT counts quadwords, not NUM.
struct Command {
    std::uint32_t word;
    enum class Kind { other, start, upload, unpack, direct };

    constexpr std::uint32_t opcode() const { return (word >> 24) & 0x7Fu; }
    constexpr std::uint32_t immediate() const { return word & 0xFFFFu; }
    constexpr std::uint32_t num() const { return (word >> 16) & 0xFFu; }
    constexpr Kind kind() const {
        switch (opcode()) {
        case 0x14: case 0x15: case 0x17: return Kind::start;
        case 0x4A: return Kind::upload;
        case 0x50: case 0x51: return Kind::direct;
        default: return opcode() >= 0x60 ? Kind::unpack : Kind::other;
        }
    }
    constexpr bool uses_vu() const {
        const auto k = kind();
        return k == Kind::start || k == Kind::upload || k == Kind::unpack;
    }
    constexpr std::uint32_t direct_qwc() const {
        if (kind() != Kind::direct) return 0;
        return immediate() ? immediate() : 65536u;
    }
    std::uint32_t data_words(const UnpackState &u) const {
        const auto count = num() ? num() : 256u;
        switch (kind()) {
        case Kind::upload: return count * 2u;
        case Kind::direct: return direct_qwc() * 4u;
        case Kind::unpack: return unpack_words(word, u, count);
        default:
            if (opcode() == 0x20) return 1;
            if (opcode() == 0x30 || opcode() == 0x31) return 4;
            return 0;
        }
    }
};

} // namespace ps2::vif
