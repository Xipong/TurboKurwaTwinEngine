// Include after the adapter's packet sink. The VU1
// interpreter owns its registers and packet walk, including wraparound
// and malformed packets. Only the queue owner may reset those registers.
#include "ee/vu1.hpp"
#include "vif.hpp"
#include "ee/hw.hpp"
#include "ps2/system.hpp"
#include "ps2/state.hpp"
#include "ps2/vu_executor.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace ps2 {
alignas(64) std::uint8_t g_vu1_code[16384];
alignas(64) std::uint8_t g_vu1_mem[16384];
}

namespace ps2::vu {
namespace {
Vu0Regs g_vu1{};
std::uint32_t g_top{}, g_itop{}, g_vu1_entry{};
std::atomic<std::uint64_t> interpreted{};

// The last kicks, oldest overwritten first, for the report of the first packet that does not end.
struct KickNote {
    std::uint32_t address = 0, qwords = 0, entry = 0;
    bool cut = false;
};
KickNote g_kicks[8];
std::uint32_t g_kick_count = 0;

// Group malformed transfers by issuing command and packet offset.
struct RunawayRow {
    std::uint64_t count = 0;
    std::uint32_t entry = 0, address = 0;
};
constexpr std::uint32_t kRunawayRows = 24;
RunawayRow g_runaway_rows[kRunawayRows];
std::uint32_t g_runaway_used = 0;
std::uint64_t g_runaway_total = 0, g_runaway_other = 0;

// The first packet that does not end prints what a log needs to find out why: the program that kicked it, the tags the GIF walks
// through, the kicks before it and VIF1's state; the next three print one line, then only the counts of the end-of-run summary.
void note_runaway(std::uint32_t first) {
    const auto entry = g_vu1_entry;
    const std::uint64_t n = ++g_runaway_total;
    RunawayRow *row = nullptr;
    for (std::uint32_t i = 0; i < g_runaway_used; ++i)
        if (g_runaway_rows[i].entry == entry && g_runaway_rows[i].address == first) row = &g_runaway_rows[i];
    if (!row && g_runaway_used < kRunawayRows) {
        row = &g_runaway_rows[g_runaway_used++];
        *row = RunawayRow{0, entry, first};
    }
    if (row) ++row->count;
    else ++g_runaway_other;
    if (n > 4) return;
    std::fprintf(stderr, "[vu1] XGKICK packet without an end, number %llu: kicked at 0x%03X by the program at entry 0x%04X, TOP %u ITOP %u\n",
                 static_cast<unsigned long long>(n), first, entry, g_top, g_itop);
    if (n > 1) return;
    std::fprintf(stderr, "[vu1] the GIF reads from there, tag by tag (it would stop at a tag with EOP 1):\n%s", describe_packet(first).c_str());
    const std::uint32_t shown = std::min<std::uint32_t>(g_kick_count, 8u);
    std::fprintf(stderr, "[vu1] the kicks before it, oldest first (address, qwords, program entry):");
    for (std::uint32_t i = shown; i >= 1; --i) {
        const KickNote &k = g_kicks[(g_kick_count - i) & 7u];
        std::fprintf(stderr, " 0x%03X/%u/0x%04X%s", k.address, k.qwords, k.entry, k.cut ? "(cut)" : "");
    }
    std::fprintf(stderr, "\n");
    vif::describe_vu1();
}

// A packet that runs past the end of the data memory goes on at its start; the queue wants it in one piece.
__attribute__((noinline)) void xgkick_wrapped(std::uint32_t first, std::uint32_t count) {
    std::uint8_t buffer[16 * 1024 + 16];
    const std::uint32_t head = 1024u - first;
    std::memcpy(buffer, g_vu1_mem + first * 16, head * 16);
    std::memcpy(buffer + head * 16, g_vu1_mem, (count - head) * 16);
    output::transfer(buffer, count);
}

// The packet walk and the diagnostic dump must agree on NREG=0 (16 lanes)
// and on the padding qword of an odd REGLIST payload.
struct KickTag {
    std::uint32_t nloop;
    bool eop;
    std::uint32_t flg, nreg, body;
};
constexpr KickTag decode_tag(std::uint64_t tag) {
    const auto loops = static_cast<std::uint32_t>(tag) & 0x7fffu;
    const auto mode = static_cast<std::uint32_t>(tag >> 58) & 3u;
    const auto lanes = static_cast<std::uint32_t>(tag >> 60);
    const auto regs = lanes ? lanes : 16u;
    const auto words = mode == 0 ? loops * regs : mode == 1 ? (loops * regs + 1) / 2 : loops;
    return {loops, bool(tag & 0x8000u), mode, regs, words};
}
static_assert(decode_tag(2).body == 32);
static_assert(decode_tag((1ull << 60) | (1ull << 58) | 3).body == 2);

// The packet is only measured here (one 8-byte read per GIF tag); the bytes are handed over where they lie in the data memory,
// which the output sink copies before it returns, so nothing is copied twice and no 16 KiB buffer is set up for each kick.
void xgkick(std::uint32_t address) {
    const std::uint32_t qwords = 1024u, first = address & (qwords - 1);
    std::uint32_t q = first, count = 0;
    bool done = false, cut = false;
    while (!done && count < qwords) {
        std::uint64_t tag;
        std::memcpy(&tag, g_vu1_mem + (q & 1023u)*16, 8);
        ++q;
        ++count;
        const auto decoded = decode_tag(tag);
        const auto body = decoded.body;
        if (body > qwords - count) {
            // The data of this tag is more than the whole memory holds, so it is no tag but vertex data or other noise: the tag and what
            // follows it are not sent; what came before it is a whole number of tags.
            --count;
            cut = true;
            break;
        }
        q += body;
        count += body;
        done = decoded.eop;
    }
    g_kicks[g_kick_count++ & 7u] = KickNote{first, count, g_vu1_entry & 16383u, cut || !done};
    if (count) {
        if (first + count <= qwords) output::transfer(g_vu1_mem + first * 16, count);
        else xgkick_wrapped(first, count);
    }
    // More than the whole memory is never a real packet: the GIF met a "tag" that is not one. The packet ends with this kick, as the
    // console's next XGKICK starts a packet of its own (gif::end_runaway_kick).
    if (cut || !done) [[unlikely]] {
        note_runaway(first);
        output::end_runaway_kick();
    }
}

Executor<1, xgkick> second{g_vu1, g_vu1_code, g_vu1_mem, halted, frame_count};
}

void serialize_vu1(ps2::state::Stream &s) {
    s.fields(g_vu1, g_top, g_itop);
    s.bytes(g_vu1_code, sizeof g_vu1_code);
    s.bytes(g_vu1_mem, sizeof g_vu1_mem);
    if (s.loading()) code_changed(1);
}

void code_changed(int unit) { code_changed(unit, UINT32_MAX); }
void code_changed(int unit, std::uint32_t pages) {
    if (unit) second.code_changed(pages);
    else code_changed_pages(pages);
}
std::uint64_t program_generation() { return second.generation(); }
std::uint64_t interpreted_calls() { return interpreted.load(std::memory_order_relaxed); }
void run(int unit, std::uint32_t address) {
    if (!unit) return run(address);
    interpreted.fetch_add(1, std::memory_order_relaxed);
    g_vu1_entry = address;
    second.run(address, g_itop, g_top);
}
// A direct COP2 launch neither consumes VIF words nor changes TOP/ITOP.
// Queue it behind previous uploads and run on the sole VU1 owner.
void start_cmsar1(std::uint32_t address) {
    // A previous double-buffered MSCAL must retire first. The shadow
    // drops its pending flag, the owner actually runs the program.
    vif::flush(1);
    if (!output::queue_start(address)) run(1, address);
}

void kick(int unit, std::uint32_t address) {
    if (unit == 1) xgkick(address);
}

void reset() {
    if (output::queue_reset()) return;
    std::memset(&g_vu1, 0, sizeof g_vu1);
    g_vu1.vf[0].w[3] = fp::kOne;
    g_top = g_itop = 0;
}

Vu0Regs &regs(int unit) { return unit ? g_vu1 : regs(); }

std::uint32_t tpc(int unit) { return regs(unit).tpc; }

void begin_vif1(std::uint32_t command, std::uint32_t top, std::uint32_t itop) {
    g_vu1_entry = command;
    g_top = top;
    g_itop = itop;
}

// The GIF tags a kick at `address` walks through, as the console's GIF reads them (the same walk as xgkick's), up to ten, one line each.
std::string describe_packet(std::uint32_t address) {
    constexpr std::uint32_t qwords = 1024;
    std::string out;
    std::uint32_t q = address & (qwords - 1), count = 0;
    for (int i = 0; i < 10 && count < qwords; ++i) {
        std::uint64_t lo, hi;
        std::memcpy(&lo, g_vu1_mem + q * 16, 8);
        std::memcpy(&hi, g_vu1_mem + q * 16 + 8, 8);
        const auto [nloop, eop, flg, nreg, body] = decode_tag(lo);
        const std::uint32_t at = q;
        ++count;
        const std::uint32_t take = std::min(body, qwords - count);
        count += take;
        q = (q + 1 + take) & (qwords - 1);
        char line[220];
        std::snprintf(line, sizeof line, "[vu1]   tag at 0x%03X: %016llX %016llX  NLOOP %u EOP %u FLG %u NREG %u, %u data qwords, next tag at 0x%03X%s\n", at,
                      static_cast<unsigned long long>(hi), static_cast<unsigned long long>(lo), nloop, eop ? 1u : 0u, flg, nreg, body, q, take < body ? " (past the end of the memory)" : "");
        out += line;
        if (eop) return out;
    }
    out += "[vu1]   (no tag with EOP 1 in the first ten)\n";
    return out;
}

std::uint64_t runaway_kicks() { return g_runaway_total; }

void runaway_summary() {
    if (!g_runaway_total) return;
    RunawayRow sorted[kRunawayRows];
    std::copy(g_runaway_rows, g_runaway_rows + g_runaway_used, sorted);
    std::sort(sorted, sorted + g_runaway_used, [](const RunawayRow &a, const RunawayRow &b) { return a.count > b.count; });
    std::fprintf(stderr, "[vu1] %llu XGKICK packets without an end, from %u different (program, address) pairs%s; the most frequent:\n", static_cast<unsigned long long>(g_runaway_total),
                 g_runaway_used, g_runaway_other ? " and more" : "");
    for (std::uint32_t i = 0; i < g_runaway_used && i < 6; ++i)
        std::fprintf(stderr, "[vu1]   %llu times: program at entry 0x%04X kicked at 0x%03X\n", static_cast<unsigned long long>(sorted[i].count), sorted[i].entry,
                     sorted[i].address);
}

std::uint32_t itop() { return g_itop; }
}
