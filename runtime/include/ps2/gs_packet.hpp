#pragma once
#include "cpu.hpp"
#include "gif_tag.hpp"
#include "gs_types.hpp"
#include "primitive_topology.hpp"
#include "vertex_channels.hpp"
#include <bit>
#include <cstring>

namespace ps2::packets {
using gs::Vertex;

struct Context {
    std::uint64_t tex0, clamp, tex1, tex2, xyoffset, miptbp1, miptbp2, scissor, alpha, test, fba, frame, zbuf;
};

struct State {
    std::uint64_t prim, prmode, prmodecont, rgbaq, st, uv, fog, texclut, scanmsk, texa, fogcol, dimx, dthe, colclamp, pabe;
    std::uint64_t bitbltbuf, trxpos, trxreg, trxdir;
    Context ctx[2];
    float q;
    Vertex queue[3];
    int count;
    std::uint32_t clut[512];
};

// PACKED strips with descriptor 0x412 carry three 16-byte attributes:
// perspective STQ, byte colour in four lanes, and XYZ with fog and cut bit.
// A cut suppresses one triangle but still advances the strip. A message
// boundary (including a wrap in VU memory) does not restart the strip.
struct StripSample {
    std::uint32_t stq[4], colour[4], position[4];
};
static_assert(sizeof(StripSample)==48);

template<class Submit>
void strip(State &s, const std::uint8_t *src, std::uint32_t count, Submit submit) {
    if (!count) return;
    StripSample v;
    auto held = s.count;
    Vertex triangle[3]{};
    if (held) triangle[0]=s.queue[0];
    if (held==2) triangle[1]=s.queue[1];
    for (auto i=0u;i<count;++i) {
        std::memcpy(&v, src+i*sizeof(StripSample), sizeof(v));
        auto &out=triangle[held];
        out.x=v.position[0]&65535u;
        out.y=v.position[1]&65535u;
        out.z=(v.position[2]>>4)&0xffffffu;
        out.f=std::uint8_t(v.position[3]>>4);
        out.r=std::uint8_t(v.colour[0]);
        out.g=std::uint8_t(v.colour[1]);
        out.b=std::uint8_t(v.colour[2]);
        out.a=std::uint8_t(v.colour[3]);
        out.s=std::bit_cast<float>(v.stq[0]);
        out.t=std::bit_cast<float>(v.stq[1]);
        out.q=std::bit_cast<float>(v.stq[2]);
        out.u=s.uv&0x3fffu;
        out.v=(s.uv>>16)&0x3fffu;
        if (held<2) { ++held; continue; }
        if (!(v.position[3]&0x8000u)) {
            submit(triangle);
        }
        mesh::advance_triangle(mesh::Topology::strip,triangle[0],triangle[1],triangle[2]);
    }
    // Publish only the continuation state. A subsequent partial packet can
    // legally supply just XYZ, inheriting both colour and perspective.
    s.count=held;
    s.queue[0]=triangle[0];
    if (held==2) s.queue[1]=triangle[1];
    std::memcpy(&s.q,v.stq+2,sizeof(s.q));
    std::memcpy(&s.st,v.stq,sizeof(s.st));
    s.rgbaq=mesh::pack_rgba8(v.colour) | (std::uint64_t(v.stq[2])<<32);
}

// The register file and vertex window persist across runs. The owner binds
// local-memory access, setup invalidation, EE signalling and draw submission.
template<class Output>
struct Decoder {
    State &s;
    Output output;

    [[gnu::always_inline]] void vertex(std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint8_t f, bool draw) {
        if (s.count >= 3) s.count = 2;
        Vertex &v = s.queue[s.count++];
        v.x = x;
        v.y = y;
        v.z = z;
        v.f = f;
        v.r = static_cast<std::uint8_t>(s.rgbaq);
        v.g = static_cast<std::uint8_t>(s.rgbaq >> 8);
        v.b = static_cast<std::uint8_t>(s.rgbaq >> 16);
        v.a = static_cast<std::uint8_t>(s.rgbaq >> 24);
        std::uint32_t qbits = static_cast<std::uint32_t>(s.rgbaq >> 32), sbits = static_cast<std::uint32_t>(s.st), tbits = static_cast<std::uint32_t>(s.st >> 32);
        std::memcpy(&v.q, &qbits, 4);
        std::memcpy(&v.s, &sbits, 4);
        std::memcpy(&v.t, &tbits, 4);
        v.u = static_cast<std::uint32_t>(s.uv) & 0x3FFFu;
        v.v = static_cast<std::uint32_t>(s.uv >> 16) & 0x3FFFu;
        mesh::kick(mesh::topology(static_cast<std::uint32_t>(s.prim)), s.queue, s.count, draw, [&](auto *v, int n) { output.draw(v, n); });
    }

    void write(std::uint32_t reg, std::uint64_t value) {
        constexpr std::uint64_t kVertexRegs = (1ull << 0x01) | (1ull << 0x02) | (1ull << 0x03) | (1ull << 0x04) | (1ull << 0x05) | (1ull << 0x0A) | (1ull << 0x0C) | (1ull << 0x0D);
        if (reg >= 64 || !((kVertexRegs >> reg) & 1u)) output.setup_changed();
        switch (reg) {
        case 0x00:
            s.prim = value;
            s.count = 0;
            break;
        case 0x01: s.rgbaq = value; break;
        case 0x02: s.st = value; break;
        case 0x03: s.uv = value; break;
        case 0x04: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                          static_cast<std::uint32_t>(value >> 32) & 0xFFFFFFu, static_cast<std::uint8_t>(value >> 56), true); break;
        case 0x05: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                          static_cast<std::uint32_t>(value >> 32), static_cast<std::uint8_t>(s.fog >> 56), true); break;
        case 0x06: case 0x07:
            s.ctx[reg - 6].tex0 = value;
            output.load_clut(value);
            break;
        case 0x08: case 0x09: s.ctx[reg - 8].clamp = value; break;
        case 0x0A: s.fog = value; break;
        case 0x0C: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                          static_cast<std::uint32_t>(value >> 32) & 0xFFFFFFu, static_cast<std::uint8_t>(value >> 56), false); break;
        case 0x0D: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                          static_cast<std::uint32_t>(value >> 32), static_cast<std::uint8_t>(s.fog >> 56), false); break;
        case 0x14: case 0x15: s.ctx[reg - 0x14].tex1 = value; break;
        case 0x16: case 0x17: {
            Context &c = s.ctx[reg - 0x16];
            const std::uint64_t mask = 0xFFFFFFE0'03F00000ull;
            c.tex0 = (c.tex0 & ~mask) | (value & mask);
            output.load_clut(c.tex0);
            break;
        }
        case 0x18: case 0x19: s.ctx[reg - 0x18].xyoffset = value; break;
        case 0x1A: s.prmodecont = value; break;
        case 0x1B: s.prmode = value; break;
        case 0x1C: s.texclut = value; break;
        case 0x22: s.scanmsk = value; break;
        case 0x34: case 0x35: s.ctx[reg - 0x34].miptbp1 = value; break;
        case 0x36: case 0x37: s.ctx[reg - 0x36].miptbp2 = value; break;
        case 0x3B: s.texa = value; break;
        case 0x3D: s.fogcol = value; break;
        case 0x40: case 0x41: s.ctx[reg - 0x40].scissor = value; break;
        case 0x42: case 0x43: s.ctx[reg - 0x42].alpha = value; break;
        case 0x44: s.dimx = value; break;
        case 0x45: s.dthe = value; break;
        case 0x46: s.colclamp = value; break;
        case 0x47: case 0x48: s.ctx[reg - 0x47].test = value; break;
        case 0x49: s.pabe = value; break;
        case 0x4A: case 0x4B: s.ctx[reg - 0x4A].fba = value; break;
        case 0x4C: case 0x4D: s.ctx[reg - 0x4C].frame = value; break;
        case 0x4E: case 0x4F: s.ctx[reg - 0x4E].zbuf = value; break;
        case 0x50: s.bitbltbuf = value; break;
        case 0x51: s.trxpos = value; break;
        case 0x52: s.trxreg = value; break;
        case 0x53:
            s.trxdir = value;
            output.begin_transfer();
            break;
        case 0x54:
            output.image(reinterpret_cast<const std::uint8_t *>(&value), 8);
            break;
        case 0x60: case 0x61: case 0x62:
            output.signal(reg, value);
            break;
        default:
            break;
        }
    }

    [[gnu::always_inline]] void packed_one(std::uint32_t reg, const Reg128 &q) {
        switch (reg) {
        case 0x0: write(0x00, q.d[0] & 0x7FFu); break;
        case 0x1:
            s.rgbaq = mesh::pack_rgba8(q.w) | (std::uint64_t(std::bit_cast<std::uint32_t>(s.q)) << 32);
            break;
        case 0x2:
            s.st = q.d[0];
            std::memcpy(&s.q, &q.w[2], 4);
            break;
        case 0x3: s.uv = (q.w[0] & 0x3FFFu) | ((q.w[1] & 0x3FFFu) << 16); break;
        case 0x4: case 0xC:
            vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, (q.w[2] >> 4) & 0xFFFFFFu,
                   static_cast<std::uint8_t>(q.w[3] >> 4), reg == 4 && !(q.w[3] & 0x8000u));
            break;
        case 0x5: case 0xD:
            vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, q.w[2],
                   static_cast<std::uint8_t>(s.fog >> 56), reg == 5 && !(q.w[3] & 0x8000u));
            break;
        case 0xA: s.fog = static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56; break;
        case 0xE: write(static_cast<std::uint32_t>(q.d[1] & 0xFFu), q.d[0]); break;
        case 0xF: break;
        default: write(reg, q.d[0]); break;
        }
    }

    void write_packed_run(const std::uint8_t *data, std::uint32_t count, std::uint64_t regs, std::uint32_t nreg, std::uint32_t reg) {
        if (nreg==3 && (regs&0xfffu)==0x412 && reg==0 && count>=3 && count%3==0 &&
            (s.prim & 7u) == 4 && unsigned(s.count) <= 2) {
            strip(s, data, count / 3, [&](const Vertex *v) {
                output.draw(v, 3);
            });
            return;
        }
        for (std::uint32_t k = 0; k < count; ++k) {
            Reg128 q;
            std::memcpy(&q, data + static_cast<std::size_t>(k) * 16, 16);
            const auto r = gif::descriptor(regs, reg);
            packed_one(r, q);
            if (++reg >= nreg) reg = 0;
        }
    }
};

} // namespace ps2::packets
