#pragma once

#include "dmac.hpp"
#include "ps2/vif_unit.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace ps2::vif {

// The last 8 commands a unit decoded, for the log when a unit loses its place in the stream (a float or a vertex read as a command).
// Three slots: VIF0, VIF1 and VIF1's copy on the VU thread. Not part of the save state. Per command the cost is three stores.
struct Seen {
    std::uint32_t cmd = 0, words = 0;
    std::uint64_t at = 0;  // the command's place in the stream, counted in words from the last reset or load
};
struct History {
    Seen last[8];
    std::uint64_t head = 0;
    std::uint64_t received = 0, unknown = 0;
    void resume(const Unit &u) {
        // The restored tail can predate every word received in this process.
        // Start a fresh history at that tail and keep the run-wide error count.
        head = 0;
        received = u.pending.size();
    }
};
constexpr const char *kLabel[3] = {"vif0", "vif1", "vif1/vu"};

inline const char *command_name(std::uint32_t cmd) {
    const Command command{cmd};
    switch (command.opcode()) {
    case 0x00: return "NOP";
    case 0x01: return "STCYCL";
    case 0x02: return "OFFSET";
    case 0x03: return "BASE";
    case 0x04: return "ITOP";
    case 0x05: return "STMOD";
    case 0x06: return "MSKPATH3";
    case 0x07: return "MARK";
    case 0x10: return "FLUSHE";
    case 0x11: return "FLUSH";
    case 0x13: return "FLUSHA";
    case 0x14: return "MSCAL";
    case 0x15: return "MSCALF";
    case 0x17: return "MSCNT";
    case 0x20: return "STMASK";
    case 0x30: return "STROW";
    case 0x31: return "STCOL";
    case 0x4A: return "MPG";
    case 0x50: return "DIRECT";
    case 0x51: return "DIRECTHL";
    default: return command.kind() == Command::Kind::unpack ? "UNPACK" : "unknown";
    }
}

// The first unknown command of a unit prints the commands before it and the DMA channel's registers, a few more print short,
// then only a count: a unit that lost its place reads every following word as a command, thousands of lines.
inline void note_unknown(int idx, History &h, std::uint32_t cmd) {
    const char *who = kLabel[idx];
    const std::uint64_t n = ++h.unknown;
    const Seen &now = h.last[(h.head - 1) & 7u];
    if (n == 1) {
        float as_float;
        std::memcpy(&as_float, &cmd, 4);
        std::fprintf(stderr, "[%s] lost the stream at word %llu: 0x%08X is not a command (as a float: %g). The commands before it, oldest first:\n",
                     who, static_cast<unsigned long long>(now.at), cmd, static_cast<double>(as_float));
        const std::uint32_t before = std::min<std::uint64_t>(h.head - 1, 7u);
        for (std::uint32_t i = before; i >= 1; --i) {
            const Seen &s = h.last[(h.head - 1 - i) & 7u];
            std::fprintf(stderr, "[%s]   word %llu: 0x%08X %s, %u data words\n", who, static_cast<unsigned long long>(s.at), s.cmd, command_name(s.cmd), s.words);
        }
        if (!before) std::fprintf(stderr, "[%s]   (none: it is the first command since the reset)\n", who);
        if (idx < 2) {
            const std::uint32_t base = idx ? 0x10009000u : 0x10008000u;
            const std::uint32_t chcr = dmac::read(base);
            std::fprintf(stderr, "[%s]   DMA channel %d now: CHCR 0x%08X (last tag id %u) MADR 0x%08X QWC %u TADR 0x%08X; the data may also have come through the direct FIFO port\n",
                         who, idx, chcr, (chcr >> 28) & 7u, dmac::read(base + 0x10), dmac::read(base + 0x20), dmac::read(base + 0x30));
        }
    } else if (n <= 5) {
        std::fprintf(stderr, "[%s] unknown command 0x%08X at word %llu\n", who, cmd, static_cast<unsigned long long>(now.at));
        if (n == 5) std::fprintf(stderr, "[%s] more unknown commands are counted, not printed\n", who);
    } else if (n == 100 || n == 10000 || n == 1000000 || n == 100000000) {
        std::fprintf(stderr, "[%s] %llu unknown commands so far\n", who, static_cast<unsigned long long>(n));
    }
}

struct VifTrace {
    History history[3]{};
    std::uint64_t commands[2][128]{};
    // One writer on the VU owner, also observed from the end-of-run report.
    std::atomic<std::uint64_t> starts_{0}, held_{0};
    static void count_up(std::atomic<std::uint64_t> &n) {
        n.store(n.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    void start(bool deferred) {
        count_up(starts_);
        if (deferred) count_up(held_);
    }

    void report(std::uint64_t interpreted) const {
        for (int u = 0; u < 2; ++u) {
            std::fprintf(stderr, "[vif%d]", u);
            for (int op = 0; op < 128; ++op)
                if (commands[u][op]) std::fprintf(stderr, " %02X:%llu", op, static_cast<unsigned long long>(commands[u][op]));
            std::fprintf(stderr, "\n");
        }
        if (const auto starts = starts_.load(std::memory_order_relaxed))
            std::fprintf(stderr, "[vif1] jobs %llu deferred %llu fallback %llu\n",
                         static_cast<unsigned long long>(starts),
                         static_cast<unsigned long long>(held_.load(std::memory_order_relaxed)),
                         static_cast<unsigned long long>(interpreted));
        for (int i = 0; i < 3; ++i)
            if (history[i].unknown) std::fprintf(stderr, "[%s] %llu unknown commands in this run\n", kLabel[i], static_cast<unsigned long long>(history[i].unknown));
    }

    // Called by the owner of the unterminated XGKICK packet.
    void describe(const Unit &u, int index) const {
        const History &h = history[index];
        std::fprintf(stderr, "[vif1] now: BASE %u OFFSET %u TOPS %u (%s), the running program got TOP %u ITOP %u; CYCLE CL %u WL %u, STMOD %u, MASK 0x%08X\n", u.base, u.ofst, u.tops,
                     u.ofst ? "double buffer" : "single buffer", u.top, u.itop, u.cycle.cl, u.cycle.wl, u.mode, u.mask);
        std::fprintf(stderr, "[vif1] %llu programs started so far, %llu of them held back until the UNPACKs behind their MSCAL were done (PS2_VIF_DEFER=0 starts them at the MSCAL)\n",
                     static_cast<unsigned long long>(starts_.load(std::memory_order_relaxed)), static_cast<unsigned long long>(held_.load(std::memory_order_relaxed)));
        const std::uint32_t before = std::min<std::uint64_t>(h.head, 8u);
        std::fprintf(stderr, "[vif1] the last %u commands it ran, oldest first:\n", before);
        for (std::uint32_t i = before; i >= 1; --i) {
            const Seen &s = h.last[(h.head - i) & 7u];
            std::fprintf(stderr, "[vif1]   word %llu: 0x%08X %s, %u data words\n", static_cast<unsigned long long>(s.at), s.cmd, command_name(s.cmd), s.words);
        }
    }
};

} // namespace ps2::vif
