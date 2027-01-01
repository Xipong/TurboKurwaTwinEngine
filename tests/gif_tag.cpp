#include "ps2/gif_stream.hpp"
#include "ps2/gs_packet.hpp"
#include <cstdlib>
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

namespace {
using namespace ps2;
struct Port {
    unsigned draws{}, signals{}, images{};
    void setup_changed() {}
    void load_clut(std::uint64_t) {}
    void begin_transfer() {}
    void image(const std::uint8_t *, std::size_t n) { images += n; }
    void signal(unsigned, std::uint64_t) { ++signals; }
    void draw(const gs::Vertex *v, int n) {
        if (n != 3 || v[0].x != 1 || v[1].x != 2 || v[2].x != 3 ||
            v[2].r != 13 || v[2].q != 2.f || v[2].z != 43) std::abort();
        ++draws;
    }
};
struct Sink {
    packets::Decoder<Port> &decoder;
    void reset_q() { decoder.s.q = 1.f; }
    void write(unsigned reg, std::uint64_t value) { decoder.write(reg, value); }
    void packed(const std::uint8_t *p, unsigned n, std::uint64_t regs, unsigned width, unsigned start) {
        decoder.write_packed_run(p, n, regs, width, start);
    }
    void image(const std::uint8_t *p, unsigned n) { decoder.output.image(p, n * 16); }
};

void split_packets() {
    // PRE selects a strip. ADC suppresses the first triangle but advances
    // its window. Follow with odd REGLIST, padding, then IMAGE2.
    std::uint64_t words[18][2]{};
    words[0][0] = (3ull<<60) | (4ull<<47) | (1ull<<46) | 4;
    words[0][1] = 0x412;
    for (unsigned i=0; i!=4; ++i) {
        words[1+i*3][1] = 0x40000000;
        words[2+i*3][0] = 10+i;
        words[3+i*3][0] = i;
        words[3+i*3][1] = ((40+i)<<4) | (i==2 ? 0x8000ull<<32 : 0);
    }
    words[13][0] = (1ull<<60) | (1ull<<58) | 3;
    words[13][1] = 3;
    words[15][0] = 123;
    words[15][1] = 999;
    words[16][0] = (3ull<<58) | 0x8001;
    for (unsigned split=0; split<=18; ++split) {
        gif::Path path;
        packets::State state{};
        packets::Decoder<Port> decoder{state,{}};
        auto *data = reinterpret_cast<const std::uint8_t *>(words);
        path.decode(data, split, Sink{decoder});
        path.decode(data+16*split, 18-split, Sink{decoder});
        if (!path.valid() || path.remaining || decoder.output.draws!=1 || state.count!=2 ||
            state.uv!=123 || state.q!=1.f || decoder.output.images!=16) std::abort();
    }
}

void masked_events() {
    constexpr std::uint64_t tag = (2ull<<60) | 0x8001;
    const std::uint64_t words[][2] = {{tag,0xef},{0,0x60},{23,0x61},{tag,0xef},{0,0x62},{29,0x62}};
    auto *bytes = reinterpret_cast<const std::uint8_t *>(words);
    gif::Path scan;
    gif::Path3 fifo;
    gif::Signals signals;
    unsigned delivered=0, events=0;
    auto out = [&](int path, const std::uint8_t *data, unsigned count) {
        if (path!=3 || std::memcmp(data, bytes+16*delivered, 16*count)) std::abort();
        delivered+=count;
    };
    auto signal = [&](unsigned reg, std::uint64_t value) {
        if (reg!=0x61+events || value!=(events ? 29 : 23)) std::abort();
        ++events;
    };
    fifo.mask(true,out);
    for (unsigned i=0;i<6;++i) {
        signals.submit(1);
        signals.scan(scan,bytes+16*i,1,true,signal);
        fifo.transfer(3,bytes+16*i,1,out);
    }
    if (events || delivered || !signals.pending()) std::abort();
    fifo.mask(false,out);
    fifo.mask(true,out);
    fifo.idle(out);
    signals.observe(fifo.held(),signal);
    if (events!=1 || delivered!=3 || fifo.held()!=3) std::abort();
    fifo.mask(false,out);
    signals.observe(fifo.held(),signal);
    if (events!=2 || delivered!=6 || signals.pending() || signals.tracking()) std::abort();
}
}

int main() {
    split_packets();
    masked_events();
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
