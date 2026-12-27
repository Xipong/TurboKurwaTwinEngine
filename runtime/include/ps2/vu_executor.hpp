#pragma once

#include "ps2/vu_ops.hpp"
#include "ps2/vu1_efu.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace ps2::vu {

struct MicroPipeline {
    // Latched by this unit's VIF at launch, independent of the other VU.
    std::uint32_t itop, top;
    vuops::FlagPipe flags{};
    // FSSET waits for the upper instruction of its pair: the sticky flags it
    // sets replace the status written by that instruction, including OPMSUB (upstream b7371e8).
    std::int32_t fsset = -1;
};

// One executor per VU. Its instruction, branch and hazard caches belong to
// this program store. The owner supplies registers, memory and the VU1 GIF port.
template<unsigned Unit, void (*Kick)(std::uint32_t) = nullptr>
class Executor {
    static_assert(Unit == 0 ? Kick == nullptr : Unit == 1 && Kick != nullptr);
    static constexpr bool Second = Unit == 1;
    static constexpr unsigned size = Second ? 16384u : 4096u;
    static constexpr unsigned kCodeMask = size - 1;
    static constexpr unsigned slots = size / 8;
    static constexpr unsigned kScanPages = Second ? UINT32_MAX : 0xffu;
    Vu0Regs &registers;
    const std::uint8_t (&program)[size];
    std::uint8_t (&memory)[size];
    bool (&halted)();
    std::uint64_t (&frame_count)();
    std::uint8_t *qword(unsigned i) { return memory + 16*(i & (kCodeMask >> 4)); }

    std::uint64_t generation_ = 1;
    struct QDelay {
        std::uint64_t generation = 0;
        std::uint32_t value = 0;
    };

    QDelay q_kind_[slots];
    struct QBranches {
        std::uint64_t generation{};
        QBranchIndex<slots> index;
    };
    QBranches q_branches_;

    void read_q(vuops::FlagPipe &pipe, Vu0Regs &r, std::uint32_t pc, std::uint32_t hi) {
        if (!pipe.q_pending || !reads_q(hi)) return;
        QDelay &d = q_kind_[(pc & kCodeMask) >> 3];
        if (d.generation != generation_) {
            const auto generation=generation_;
            auto &branches=q_branches_;
            d.value=q_read_kind_with_branches(program,kCodeMask,pc,[&]() -> const QBranchIndex<slots> & {
                if(branches.generation!=generation) {
                    branches.index.rebuild(program,kCodeMask);
                    branches.generation=generation;
                }
                return branches.index;
            });
            d.generation=generation;
        }
        if (d.value == kQNew) pipe.flush_q(r);
        else if (d.value == kQDynamic) pipe.sync_q(r);
    }

    std::uint64_t reported_ = 0;

    struct UpperOut {
        int target = -1;
        Reg128 value{};
        unsigned dest = 0;
        bool flags = false;
        bool has_clip = false;
        std::uint32_t clip = 0;
    };

    template <typename F>
    UpperOut lanes(int target, unsigned dest, bool flags, F f) {
        UpperOut o;
        o.target = target;
        o.dest = dest;
        o.flags = flags;
        for (int i = 0; i < 4; ++i)
            if (dest & (8u >> i)) o.value.w[i] = f(i);
        return o;
    }

    UpperOut upper(Vu0Regs &r, std::uint32_t w) {
        using enum UpperOp;
        const auto [opcode, target, dest, fraction, flags] = upper_instruction(w);
        const auto &s = r.vf[(w >> 11) & 31u];
        const auto &t = r.vf[(w >> 16) & 31u];
        const auto rhs = [&](int i) {
            switch (opcode.source) {
            case UpperSource::Q: return r.q;
            case UpperSource::I: return r.i;
            case UpperSource::Bc: return t.w[w & 3u];
            default: return t.w[i];
            }
        };
        const auto result = [&](auto value) { return lanes(target, dest, flags, value); };
        switch (opcode.op) {
        case Add: return result([&](int i) { return fp::add(s.w[i], rhs(i)); });
        case Sub: return result([&](int i) { return fp::sub(s.w[i], rhs(i)); });
        case Mul: return result([&](int i) { return fp::mul(s.w[i], rhs(i)); });
        case Madd: return result([&](int i) { return fp::add(r.acc.w[i], fp::mul(s.w[i], rhs(i))); });
        case Msub: return result([&](int i) { return fp::sub(r.acc.w[i], fp::mul(s.w[i], rhs(i))); });
        case Max: return result([&](int i) { return fp::max(s.w[i], rhs(i)); });
        case Min: return result([&](int i) { return fp::min(s.w[i], rhs(i)); });
        case Abs: return result([&](int i) { return s.w[i] & fp::kAbs; });
        case Ftoi: return result([&](int i) { return fp::to_fixed(s.w[i], fraction); });
        case Itof: return result([&](int i) { return fp::from_fixed(s.sw[i], fraction); });
        case Opmula: return result([&](int i) { return fp::mul(s.w[(i + 1) % 3], t.w[(i + 2) % 3]); });
        case Opmsub: return result([&](int i) { return fp::sub(r.acc.w[i], fp::mul(s.w[(i + 1) % 3], t.w[(i + 2) % 3])); });
        case Clip: {
            UpperOut out;
            out.has_clip = true;
            out.clip = clip_value(r, s, t.w[3]);
            return out;
        }
        default: return {};
        }
    }

    struct Decoded {
        std::uint32_t lo = 0, hi = 0;
        bool valid = false;
        VfUse use;
    };

    Decoded decoded_[slots];
    // Only flag/clip/quotient readers make pipeline issue cycles observable.
    bool clock_used_ = true;
    bool scan_ = true;
    std::uint32_t scan_dirty_ = kScanPages;
    std::uint32_t clock_pages_{};

    Decoded decode_upper(std::uint32_t lo, std::uint32_t hi) {
        return {lo, hi, true, vf_use(lo, hi)};
    }

    bool scan_page(const std::uint8_t *code) {
        for (std::uint32_t pc = 0; pc < 512u; pc += 8) {
            std::uint32_t lo, hi;
            std::memcpy(&lo, code + pc, 4);
            std::memcpy(&hi, code + pc + 4, 4);
            if (reads_q(hi)) return true;
            if (hi & 0x80000000u) continue;
            switch (lo >> 25) {
            case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:
            case 0x16: case 0x17: case 0x18: case 0x1A: case 0x1B: case 0x1C:
                return true;
            case 0x40:
                if (waits_q(lo, hi) || q_unit_latency(lo, hi)) return true;
                break;
            default: break;
            }
        }
        return false;
    }

    void scan_hazards(const std::uint8_t *code) {
        // Keep unexamined pages dirty when an unchanged page already proves a
        // reader exists. Removing that last witness resumes the pending scan.
        while (scan_dirty_ && !clock_pages_) {
            const auto page = std::countr_zero(scan_dirty_);
            const auto bit = std::uint32_t{1} << page;
            if (scan_page(code + (page << 9))) clock_pages_ |= bit;
            scan_dirty_ &= ~bit;
        }
        clock_used_ = clock_pages_ != 0;
        scan_ = false;
    }

    void commit(Vu0Regs &r, const UpperOut &o) {
        if (o.target < 0) return;
        if (o.target > 0) {
            Reg128 &dst = o.target == kAcc ? r.acc : r.vf[o.target];
            for (int i = 0; i < 4; ++i)
                if (o.dest & (8u >> i)) dst.w[i] = o.value.w[i];
        }
        if (o.flags) vuops::flags(r, o.value, o.dest);
    }

    // A VU branch that reads an integer register the instruction right before it
    // wrote sees the value from before that write: the integer pipeline commits
    // after the branch unit reads, and compiled game code counts on it (a loop
    // that decrements its counter just before testing it runs one pass more). A
    // flag reading instruction (FMAND, FCAND...) writing the register does not
    // delay it. PCSX2 calls this the branch VI delay.
    struct BranchView {
        struct Step {
            std::uint16_t before{};
            std::uint8_t reg{};
        };
        std::array<Step,4> hist{};

        // The newest contiguous writes to the same non-exempt register
        // hide that one register from a conditional branch. Other VI
        // operands read the live state (the branch reads before it writes).
        Step resolve() const {
            const auto reg=hist[0].reg;
            if(!reg) return {};
            auto value=hist[0].before;
            for(unsigned i=1;i<hist.size() && hist[i].reg==reg;++i)
                value=hist[i].before;
            return {value,reg};
        }
        static Step capture(const Vu0Regs &r,std::uint32_t lo,std::uint32_t hi) {
            const auto reg=vi_written_reg(lo,hi);
            if(!reg || branch_delay_exempt(lo)) return {};
            return {r.vi[reg],static_cast<std::uint8_t>(reg)};
        }
        void commit(Step step) {
            for(unsigned i=static_cast<unsigned>(hist.size())-1;i>0;--i)
                hist[i]=hist[i-1];
            hist[0]=step;
        }
    };

    void lower(MicroPipeline &pipeline, std::uint32_t w, std::uint32_t pc, std::uint32_t &npc, bool &branch, const BranchView &view) {
        Vu0Regs &r = registers;
        const unsigned dest = (w >> 21) & 15u, it = (w >> 16) & 15u, is = (w >> 11) & 15u, id = (w >> 6) & 15u;
        const std::uint32_t ft = (w >> 16) & 31u, fs = (w >> 11) & 31u;
        const std::int32_t imm11 = static_cast<std::int32_t>(w << 21) >> 21;
        auto &pipe = pipeline.flags;
        const auto branch_to = [&](std::uint32_t target) {
            npc = target & kCodeMask;
            branch = true;
        };
        if ((w >> 25) == 0x40u) {
            const unsigned funct = w & 63u;
            if (funct < 0x3C) {
                switch (funct) {
                case 0x30: vuops::set_vi(r, id, r.vi[is] + r.vi[it]); break;
                case 0x31: vuops::set_vi(r, id, r.vi[is] - r.vi[it]); break;
                case 0x32: vuops::set_vi(r, it, r.vi[is] + static_cast<std::uint32_t>(static_cast<std::int32_t>(((w >> 6) & 31u) << 27) >> 27)); break;
                case 0x34: vuops::set_vi(r, id, r.vi[is] & r.vi[it]); break;
                case 0x35: vuops::set_vi(r, id, r.vi[is] | r.vi[it]); break;
                default:
                    if (reported_++ < 32) std::fprintf(stderr, "[vu] lower op 0x%08X at 0x%04X\n", w, pc);
                    break;
                }
                return;
            }
            const unsigned index = ((w >> 6) & 31u) * 4u + (funct & 3u);
            const unsigned fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;
            if (!Second && (index == 0x64 || index == 0x6C || (index >= 0x70 && index < 0x7F && index != 0x77)))
                throw std::runtime_error("Unsupported VU0 micro instruction");
            switch (index) {
            case 0x30: if (ft) for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) r.vf[ft].w[i] = r.vf[fs].w[i]; break;
            case 0x31: if (ft) { const Reg128 s = r.vf[fs]; for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) r.vf[ft].w[i] = s.w[(i + 1) & 3]; } break;
            case 0x34: {
                const std::uint8_t *q = qword(r.vi[is]);
                if (ft) for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(&r.vf[ft].w[i], q + i * 4, 4);
                vuops::set_vi(r, is, r.vi[is] + 1u);
                break;
            }
            case 0x35: {
                std::uint8_t *q = qword(r.vi[it]);
                for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(q + i * 4, &r.vf[fs].w[i], 4);
                vuops::set_vi(r, it, r.vi[it] + 1u);
                break;
            }
            case 0x36: {
                vuops::set_vi(r, is, r.vi[is] - 1u);
                const std::uint8_t *q = qword(r.vi[is]);
                if (ft) for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(&r.vf[ft].w[i], q + i * 4, 4);
                break;
            }
            case 0x37: {
                vuops::set_vi(r, it, r.vi[it] - 1u);
                std::uint8_t *q = qword(r.vi[it]);
                for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(q + i * 4, &r.vf[fs].w[i], 4);
                break;
            }
            case 0x38: {
                const std::uint32_t before = pipe.begin_q(r);
                vu::div(r, r.vf[fs].w[fsf], r.vf[ft].w[ftf]);
                pipe.end_q(r, before, 7);
                break;
            }
            case 0x39: {
                const std::uint32_t before = pipe.begin_q(r);
                vu::sqrt(r, r.vf[ft].w[ftf]);
                pipe.end_q(r, before, 7);
                break;
            }
            case 0x3A: {
                const std::uint32_t before = pipe.begin_q(r);
                vu::rsqrt(r, r.vf[fs].w[fsf], r.vf[ft].w[ftf]);
                pipe.end_q(r, before, 13);
                break;
            }
            case 0x3B: pipe.flush_q(r); break;
            case 0x3C: vuops::set_vi(r, it, r.vf[fs].w[fsf]); break;
            case 0x3D: if (ft) { const std::uint32_t v = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(r.vi[is]))); for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) r.vf[ft].w[i] = v; } break;
            case 0x3E: {
                const std::uint8_t *q = qword(r.vi[is]);
                for (int i = 0; i < 4; ++i)
                    if (dest & (8u >> i)) {
                        std::uint16_t v;
                        std::memcpy(&v, q + i * 4, 2);
                        vuops::set_vi(r, it, v);
                        break;
                    }
                break;
            }
            case 0x3F: {
                std::uint8_t *q = qword(r.vi[is]);
                const std::uint32_t v = r.vi[it];
                for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(q + i * 4, &v, 4);
                break;
            }
            case 0x40:
                r.r = vu::rand_next(r.r);
                if (ft) for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) r.vf[ft].w[i] = r.r | fp::kOne;
                break;
            case 0x41: if (ft) for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) r.vf[ft].w[i] = (r.r & 0x7FFFFFu) | fp::kOne; break;
            case 0x42: r.r = r.vf[fs].w[fsf] & 0x7FFFFFu; break;
            case 0x43: r.r = (r.r ^ r.vf[fs].w[fsf]) & 0x7FFFFFu; break;
            case 0x64: if (ft) for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) r.vf[ft].w[i] = r.p; break;
            case 0x68: vuops::set_vi(r, it, Second ? pipeline.top : 0u); break;
            case 0x69: vuops::set_vi(r, it, pipeline.itop); break;
            case 0x6C:
                if constexpr (Second) Kick(r.vi[is]);
                break;
            case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D: case 0x7E:
                vuops::efu(r, index, fs, fsf);
                break;
            case 0x7B: break;
            default:
                if (reported_++ < 32) std::fprintf(stderr, "[vu] lower special 0x%X (0x%08X) at 0x%04X\n", index, w, pc);
                break;
            }
            return;
        }
        const std::uint32_t target = pc + 8u + static_cast<std::uint32_t>(imm11) * 8u;
        switch (w >> 25) {
        case 0x00: {
            const std::uint8_t *q = qword(r.vi[is] + static_cast<std::uint32_t>(imm11));
            if (ft) for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(&r.vf[ft].w[i], q + i * 4, 4);
            break;
        }
        case 0x01: {
            std::uint8_t *q = qword(r.vi[it] + static_cast<std::uint32_t>(imm11));
            for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(q + i * 4, &r.vf[fs].w[i], 4);
            break;
        }
        case 0x04: {
            const std::uint8_t *q = qword(r.vi[is] + static_cast<std::uint32_t>(imm11));
            for (int i = 0; i < 4; ++i)
                if (dest & (8u >> i)) {
                    std::uint16_t v;
                    std::memcpy(&v, q + i * 4, 2);
                    vuops::set_vi(r, it, v);
                    break;
                }
            break;
        }
        case 0x05: {
            std::uint8_t *q = qword(r.vi[is] + static_cast<std::uint32_t>(imm11));
            const std::uint32_t v = r.vi[it];
            for (int i = 0; i < 4; ++i) if (dest & (8u >> i)) std::memcpy(q + i * 4, &v, 4);
            break;
        }
        case 0x08: vuops::set_vi(r, it, r.vi[is] + (((w >> 10) & 0x7800u) | (w & 0x7FFu))); break;
        case 0x09: vuops::set_vi(r, it, r.vi[is] - (((w >> 10) & 0x7800u) | (w & 0x7FFu))); break;
        case 0x10: vuops::set_vi(r, 1, (pipe.clip() & 0xFFFFFFu) == (w & 0xFFFFFFu) ? 1u : 0u); break;
        case 0x11:
            r.clip = w & 0xFFFFFFu;
            pipe.set_clip(r.clip, pipe.t - 4u);
            break;
        case 0x12: vuops::set_vi(r, 1, (pipe.clip() & w & 0xFFFFFFu) ? 1u : 0u); break;
        case 0x13: vuops::set_vi(r, 1, ((pipe.clip() | w) & 0xFFFFFFu) == 0xFFFFFFu ? 1u : 0u); break;
        case 0x14: vuops::set_vi(r, it, (pipe.status() & 0xFFFu) == ((((w >> 10) & 0x800u) | (w & 0x7FFu))) ? 1u : 0u); break;
        case 0x15:
            pipeline.fsset = static_cast<std::int32_t>((((w >> 10) & 0x800u) | (w & 0x7FFu)) & 0xFC0u);
            break;
        case 0x16: vuops::set_vi(r, it, pipe.status() & (((w >> 10) & 0x800u) | (w & 0x7FFu))); break;
        case 0x17: vuops::set_vi(r, it, (pipe.status() & 0xFFFu) | (((w >> 10) & 0x800u) | (w & 0x7FFu))); break;
        case 0x18: vuops::set_vi(r, it, (pipe.mac() & 0xFFFFu) == r.vi[is] ? 1u : 0u); break;
        case 0x1A: vuops::set_vi(r, it, pipe.mac() & r.vi[is]); break;
        case 0x1B: vuops::set_vi(r, it, (pipe.mac() & 0xFFFFu) | r.vi[is]); break;
        case 0x1C: vuops::set_vi(r, it, pipe.clip() & 0xFFFu); break;
        case 0x20: branch_to(target); break;
        case 0x21: vuops::set_vi(r, it, (pc + 16u) / 8u); branch_to(target); break;
        case 0x24: branch_to(static_cast<std::uint32_t>(r.vi[is]) * 8u); break;
        case 0x25: { const std::uint32_t t = static_cast<std::uint32_t>(r.vi[is]) * 8u; vuops::set_vi(r, it, (pc + 16u) / 8u); branch_to(t); break; }
        case 0x28: case 0x29: case 0x2C: case 0x2D: case 0x2E: case 0x2F: {
            const auto delayed = view.resolve();
            const auto bvi = [&](unsigned k) -> std::uint16_t {
                return delayed.reg && delayed.reg == k ? delayed.before : r.vi[k];
            };
            const auto value = bvi(is);
            switch (w >> 25) {
            case 0x28: if (value == bvi(it)) branch_to(target); break;
            case 0x29: if (value != bvi(it)) branch_to(target); break;
            case 0x2C: if (static_cast<std::int16_t>(value) < 0) branch_to(target); break;
            case 0x2D: if (static_cast<std::int16_t>(value) > 0) branch_to(target); break;
            case 0x2E: if (static_cast<std::int16_t>(value) <= 0) branch_to(target); break;
            case 0x2F: if (static_cast<std::int16_t>(value) >= 0) branch_to(target); break;
            }
            break;
        }
        default:
            if (reported_++ < 32) std::fprintf(stderr, "[vu] lower 0x%08X at 0x%04X\n", w, pc);
            break;
        }
    }

public:
    constexpr Executor(Vu0Regs &regs, const std::uint8_t (&code)[size], std::uint8_t (&data)[size],
                       bool (&stop)(), std::uint64_t (&frame)())
        : registers(regs), program(code), memory(data), halted(stop), frame_count(frame) {}

    std::uint64_t generation() const { return generation_; }

    void code_changed(std::uint32_t pages = UINT32_MAX) {
        if (!pages) return;
        const auto dirty = pages & kScanPages;
        scan_dirty_ |= dirty;
        clock_pages_ &= ~dirty;
        scan_ = !clock_pages_;
        ++generation_;
    }

    void run(std::uint32_t address, std::uint32_t itop, std::uint32_t top = 0) {
        MicroPipeline pipeline{itop, top};
        Vu0Regs &r = registers;
        if (scan_) scan_hazards(program);
        static const bool log_calls = !Second && std::getenv("PS2_VU0_LOG") != nullptr;
        auto log_state = [&](const char *tag) {  // PS2_VU0_LOG=1: what each VU0 call sees and leaves (hashes of the code, the data and the registers), to compare two runs
            auto fnv = [](const void *p, std::size_t len) { std::uint32_t h = 2166136261u; for (std::size_t i = 0; i < len; ++i) h = (h ^ static_cast<const std::uint8_t *>(p)[i]) * 16777619u; return h; };
            std::fprintf(stderr, "[%s] frame %llu addr %04X code %08X data %08X vf %08X vi", tag, static_cast<unsigned long long>(frame_count()), address, fnv(program, 4096), fnv(memory, 4096), fnv(r.vf, 32 * 16));
            for (int i = 0; i < 16; ++i) std::fprintf(stderr, " %04X", r.vi[i]);
            std::fprintf(stderr, " q %08X i %08X r %08X mac %04X st %03X clip %06X acc %08X\n", r.q, r.i, r.r, r.mac, r.status, r.clip, fnv(&r.acc, 16));
        };
        if (log_calls) log_state("vu0call");
        const bool clock = clock_used_;
        auto &pipe = pipeline.flags;
        pipe.start(r);
        std::uint32_t vf_ready[32][4] = {}, vi_ready[16] = {};
        Decoded *cache = decoded_;
        std::uint32_t pc = address & kCodeMask, npc = (pc + 8u) & kCodeMask;
        bool ending = false;
        BranchView view;
        for (std::uint32_t steps = 0; steps < 1'000'000; ++steps) {
            if (!(steps & 0xFFu) && halted()) return;  // the window was closed: a program that does not end must not hold the close up for seconds
            std::uint32_t lo, hi;
            std::memcpy(&lo, program + pc, 4);
            std::memcpy(&hi, program + pc + 4, 4);
            const std::uint32_t current = pc;
            pc = npc;
            npc = (npc + 8u) & kCodeMask;
            if (clock) {
                Decoded &d = cache[current >> 3];
                if (!d.valid || d.lo != lo || d.hi != hi) d = decode_upper(lo, hi);
                pipe.t = issue_cycle(d.use, pipe.t + 1u, vf_ready, vi_ready, pipe.q_ready);
                retire(d.use, pipe.t, vf_ready, vi_ready);
            } else {
                ++pipe.t;
            }
            read_q(pipe, r, current, hi);
            UpperOut out = upper(r, hi);
            bool branch = false;
            const auto was=BranchView::capture(r,lo,hi);
            if (hi & 0x80000000u) {
                r.i = lo;
            } else {
                std::uint32_t target = npc;
                lower(pipeline, lo, current, target, branch, view);
                if (branch) npc = target;
            }
            view.commit(was);
            commit(r, out);
            if (out.target >= 0 && out.flags) pipe.set_mac(r.mac, r.status);
            if (pipeline.fsset >= 0) {
                r.status = (r.status & 0x3Fu) | static_cast<std::uint32_t>(pipeline.fsset);
                pipe.force_mac(r.mac, r.status);
                pipeline.fsset = -1;
            }
            if (out.has_clip) {
                r.clip = out.clip;
                pipe.set_clip(out.clip, pipe.t);
            }
            r.vf[0].d[0] = 0;
            r.vf[0].w[2] = 0;
            r.vf[0].w[3] = fp::kOne;
            r.vi[0] = 0;
            if (ending) {
                if (log_calls) log_state("vu0ret");
                pipe.flush_q(r);
                r.tpc = pc;
                return;
            }
            if (hi & 0x40000000u) ending = true;
        }
        std::fprintf(stderr, "[vu] program at 0x%04X did not end\n", address);
        if (std::getenv("PS2_VU_TRACE_STUCK")) {  // where a program that never ends is stuck
            std::fprintf(stderr, "[vu] stuck at pc 0x%04X, vi:", pc);
            for (int i = 0; i < 16; ++i) std::fprintf(stderr, " %04X", r.vi[i]);
            std::fprintf(stderr, "\n[vu] code around pc:");
            for (std::uint32_t k = 0; k < 8; ++k) {
                const std::uint32_t a = (pc + k * 8u - 24u) & kCodeMask;
                std::uint32_t lo, hi;
                std::memcpy(&lo, program + a, 4);
                std::memcpy(&hi, program + a + 4, 4);
                std::fprintf(stderr, " [%04X] %08X %08X", a, hi, lo);
            }
            std::fprintf(stderr, "\n");
        }
    }
};

} // namespace ps2::vu
