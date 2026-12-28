#pragma once

#include "ps2/vif_transfer.hpp"
#include <cstddef>
#include <utility>
#include <vector>

namespace ps2::vif {

struct Unit : UnpackState {
    std::uint32_t stat = 0, err = 0, mark = 0, code = 0;
    std::uint32_t itops = 0, base = 0, ofst = 0, tops = 0, itop = 0, top = 0, vu_addr = 0;
    bool dbf = false, stalled = false, vu_pending = false;
    std::vector<std::uint32_t> pending;
};

inline constexpr std::uint32_t kStatMrk = 0x40u, kStatVis = 0x400u, kStatInt = 0x800u;
// What the DMA can push into a stalled unit: 4 quadwords on VIF0, 8 on VIF1.
inline constexpr std::uint32_t kFifoWords[2] = {16u, 32u};

// The adapter owns the VU/GIF destination. Both ports use the same
// register commands, even when a VU thread is also tracking the stream.
inline bool control(Unit &u, std::uint32_t op, std::uint32_t imm, const std::uint32_t *data) {
    switch (op) {
    case 0x00: break;
    case 0x01:
        u.cycle = TransferCycle::decode(imm);
        break;
    case 0x02: u.ofst = imm & 0x3FFu; u.dbf = false; u.tops = u.base; break;
    case 0x03: u.base = imm & 0x3FFu; break;
    case 0x04: u.itops = imm & 0x3FFu; break;
    case 0x05: u.mode = imm & 3u; break;
    case 0x07: u.mark = imm; u.stat |= kStatMrk; break;
    case 0x10: case 0x11: case 0x13: break;
    case 0x20: u.mask = data[0]; break;
    case 0x30: std::memcpy(u.row, data, 16); break;
    case 0x31: std::memcpy(u.col, data, 16); break;
    default: return false;
    }
    return true;
}

inline void interrupt(Unit &u, std::uint32_t op) {
    u.stat |= kStatInt;
    if (op != 0x07) { // MARK raises INT without stalling.
        u.stat |= kStatVis;
        u.stalled = true;
    }
}

// Inspect before reading the payload so a port can reject an unsupported
// transfer even when only its command word has arrived.
inline std::size_t decode(Unit &u, int unit, const std::uint32_t *words, std::size_t count,
                          auto inspect, auto execute) {
    std::size_t pos = 0;
    while (pos < count && !u.stalled) {
        const auto cmd = words[pos];
        inspect(cmd);
        const auto need = data_words(cmd, u);
        if (need > count - pos - 1) {
            u.code = cmd;
            if ((cmd & 0x60000000u) == 0x60000000u) {
                const auto num = (cmd >> 16) & 255u;
                u.num = unit == 1 && !num ? 256u : num;
            }
            break;
        }
        execute(cmd, words + pos + 1, need, pos);
        pos += 1 + need;
    }
    return pos;
}

inline void process_pending(Unit &u, auto run) {
    const auto pos = run(u.pending.data(), u.pending.size());
    u.pending.erase(u.pending.begin(), u.pending.begin() + static_cast<std::ptrdiff_t>(pos));
}

// A DMA tag can contribute only two words. Retain the incomplete tail,
// and process complete commands directly from the incoming transfer.
inline void feed(Unit &u, const std::uint32_t *words, std::uint32_t count, auto run) {
    if (!u.pending.empty() && !u.stalled) {
        // An unstalled run keeps only its final, incomplete command.
        // Finish that command in owned storage, not the rest of this DMA feed.
        const std::size_t old = u.pending.size();
        const std::size_t command_words = 1 + data_words(u.pending.front(), u);
        if (old >= command_words) {
            // A restored FIFO need not have been left by this parser.
            if (count) u.pending.insert(u.pending.end(), words, words + count);
            process_pending(u, [&](auto p, auto n) { return run(p, n, n); });
            return;
        }
        const std::size_t missing = command_words - old;
        const std::size_t take = std::min<std::size_t>(count, missing);
        if (take) u.pending.insert(u.pending.end(), words, words + take);
        if (take < missing) return;
        run(u.pending.data(), u.pending.size(), old + count);
        u.pending.clear();
        words += take;
        count -= static_cast<std::uint32_t>(take);
    }
    if (!count) return;
    if (!u.stalled) {
        const std::size_t pos = run(words, count, count);
        if (pos < count) u.pending.assign(words + pos, words + count);
    } else {
        u.pending.insert(u.pending.end(), words, words + count);
    }
}

// The DMA keeps sending into a stalled unit until the unit's FIFO is full.
inline bool fifo_full(const Unit &u, int unit) {
    return u.stalled && u.pending.size() > kFifoWords[unit];
}

inline std::uint32_t read_register(const Unit &u, int unit, std::uint32_t reg, bool downloading) {
    switch (reg) {
    case 0x00: {
        // VPS: 2 while a command waits behind a stall, 1 while a command waits for its data.
        const std::uint32_t vps = u.pending.empty() ? 0u : u.stalled ? 2u : 1u;
        std::uint32_t stat = u.stat | vps | (u.dbf ? 0x80u : 0u);
        // With FDR set the FIFO runs in reverse, and a download keeps it as full as the
        // game drains it: sceGsExecStoreImage polls FQC before each qword it reads.
        if (downloading && unit == 1 && (u.stat & 0x800000u)) stat |= 16u << 24;
        return stat;
    }
    case 0x20: return u.err;
    case 0x30: return u.mark;
    case 0x40: return u.cycle.encoded();
    case 0x50: return u.mode;
    case 0x60: return u.num;
    case 0x70: return u.mask;
    case 0x80: return u.code;
    case 0x90: return u.itops;
    case 0xA0: return u.base;
    case 0xB0: return u.ofst;
    case 0xC0: return u.tops;
    case 0xD0: return u.itop;
    case 0xE0: return u.top;
    default:
        if (reg >= 0x100 && reg < 0x140) return u.row[(reg - 0x100) >> 4];
        if (reg >= 0x140 && reg < 0x180) return u.col[(reg - 0x140) >> 4];
        return 0;
    }
}

inline void write_register(Unit &u, int unit, std::uint32_t reg, std::uint32_t value, auto resume) {
    switch (reg) {
    case 0x00:
        if (unit == 1) u.stat = (u.stat & ~0x800000u) | (value & 0x800000u);
        break;
    case 0x10:
        if (value & 1u) {
            // FBRST cancels the pending command but keeps the upload configuration.
            Unit fresh{};
            std::memcpy(fresh.row, u.row, sizeof fresh.row);
            std::memcpy(fresh.col, u.col, sizeof fresh.col);
            fresh.cycle = u.cycle;
            fresh.mode = u.mode;
            fresh.mask = u.mask;
            fresh.itops = u.itops;
            fresh.base = u.base;
            fresh.ofst = u.ofst;
            fresh.tops = u.base;  // the double-buffer flag is clear again, so the next buffer is at BASE
            u = std::move(fresh);
        }
        if (value & 8u) {
            u.stat &= ~0x3F00u;
            if (u.stalled) {
                u.stalled = false;
                resume();
            }
        }
        break;
    case 0x20: u.err = value; break;
    case 0x30: u.mark = value; u.stat &= ~kStatMrk; break;
    default:
        if (reg >= 0x100 && reg < 0x140) u.row[(reg - 0x100) >> 4] = value;
        else if (reg >= 0x140 && reg < 0x180) u.col[(reg - 0x140) >> 4] = value;
        break;
    }
}

// Saving drains deferred VU starts. A load cannot execute one left over
// from the timeline that it just replaced.
inline void serialize_unit(auto &s, Unit &u) {
    s.pod(u.stat);
    s.pod(u.err);
    s.pod(u.mark);
    auto cycle = u.cycle.encoded();
    s.pod(cycle);
    if (s.loading()) {
        u.cycle = TransferCycle::decode(cycle);
        u.vu_pending = false;
    }
    s.pod(u.mode);
    s.pod(u.num);
    s.pod(u.mask);
    s.pod(u.code);
    s.pod(u.itops);
    s.pod(u.base);
    s.pod(u.ofst);
    s.pod(u.tops);
    s.pod(u.itop);
    s.pod(u.top);
    s.pod(u.row);
    s.pod(u.col);
    s.pod(u.dbf);
    s.pod(u.stalled);
    s.vec(u.pending);
}

} // namespace ps2::vif
