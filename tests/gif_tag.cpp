#include "ps2/gif_tag.hpp"
#include <cstdint>
#include <cstring>

using ps2::gif::Tag;

// NREG=0 means sixteen descriptors. The final REGLIST lane is padding.
static_assert(Tag{2}.body_qwords() == 32);
constexpr Tag odd{(1ull << 60) | (1ull << 58) | 3};
static_assert(odd.values() == 3 && odd.body_qwords() == 2);
static_assert(!odd.eop() && !odd.pre() && odd.prim() == 0);
constexpr Tag empty{(0x7ffull << 47) | (1ull << 46) | 0x8000};
static_assert(empty.eop() && empty.pre() && empty.prim() == 0x7ff && !empty.values());

int main() {
    for (unsigned lane=0; lane<16; ++lane)
        if (ps2::gif::descriptor(0xfedcba9876543210ull,lane) != lane) return 1;

    // Include both IMAGE modes, all alignments of odd REGLIST records and
    // sizes above a VU1 bank. The packet walker owns the bank limit.
    for (unsigned flags=0; flags<4; ++flags) {
        for (unsigned regs=1; regs<=16; ++regs) {
            for (unsigned loops=0; loops<=0x7fff; ++loops) {
                const auto raw = (std::uint64_t(regs & 15u) << 60) | (std::uint64_t(flags) << 58) |
                                 (0x4abull << 47) | (1ull << 46) | 0x8000 | loops;
                std::uint8_t bytes[9];
                std::memcpy(bytes+1,&raw,8);
                const auto tag = Tag::read(bytes+1);
                if (tag.loops()!=loops || tag.mode()!=flags || tag.nreg()!=regs ||
                    !tag.eop() || !tag.pre() || tag.prim()!=0x4ab) return 2;
                const auto values = flags<2 ? loops*regs : loops;
                const auto size = values*(flags==1 ? 8u : 16u);
                if (tag.values()!=values || tag.body_qwords()!=(size+15)/16) return 3;
            }
        }
    }
}
