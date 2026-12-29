#pragma once

// Exercise each adapter's real VIF stream, register reads, VU memory and
// checkpoint reader without guest data or a graphics device.
#include "dmac.hpp"
#include "ee/hw.hpp"
#include "ps2/ram_layout.hpp"
#include "vif.hpp"
#include "vu_micro.hpp"
#include "ps2/state.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

namespace ps2::test::vif_cycle {
int failed = 0;
void check(bool ok, const char *what, int unit) {
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL (VIF%d): %s\n", unit, what); }
}

// Data words that read as STCYCL commands: a UNPACK that takes too little data leaves them to be run, and CYCLE shows it.
constexpr std::uint32_t kData = 0x01002000u;
constexpr std::uint32_t kStcycl = 0x01000000u, kMark = 0x07000000u, kStmask = 0x20000000u, kStcol = 0x31000000u;
// V4-32 (0x6C), with the mask bit (0x10) when asked for; NUM and the address in VU memory.
std::uint32_t unpack_v4_32(std::uint32_t num, std::uint32_t addr, bool masked = false) {
    return (masked ? 0x7C000000u : 0x6C000000u) | (num << 16) | addr;
}

// `data` words kData + i, so every word of the stream can be told apart in VU memory.
std::vector<std::uint32_t> stream(std::uint32_t cycle, bool set_cycle, std::uint32_t num, std::uint32_t data_words, std::uint32_t mark, bool masked = false) {
    std::vector<std::uint32_t> w;
    if (set_cycle) w.push_back(kStcycl | cycle);
    if (masked) {
        w.push_back(kStmask); w.push_back(0xAAAAAAAAu);
        w.push_back(kStcol); w.push_back(1); w.push_back(2); w.push_back(3); w.push_back(4);
    }
    w.push_back(unpack_v4_32(num, 0, masked));
    for (std::uint32_t i = 0; i < data_words; ++i) w.push_back(kData + i);
    w.push_back(kMark | mark);  // a command right behind the data: it only runs when the UNPACK took exactly its data
    return w;
}

// The stream fed in one piece, or cut after `cut` words (a DMA tag boundary inside the UNPACK).
void feed(int unit, const std::vector<std::uint32_t> &w, std::size_t cut = 0) {
    if (!cut || cut >= w.size()) { ps2::vif::transfer_words(unit, w.data(), static_cast<std::uint32_t>(w.size())); return; }
    ps2::vif::transfer_words(unit, w.data(), static_cast<std::uint32_t>(cut));
    ps2::vif::transfer_words(unit, w.data() + cut, static_cast<std::uint32_t>(w.size() - cut));
}

// VIF0 and VIF1 have different stores. A worker shadow is never a third device.
struct Port {
    int unit;
    std::span<std::uint8_t> data, code;
    void (*code_changed)();

    std::uint32_t quad_word(std::uint32_t quad, int word) const {
        std::uint32_t value;
        std::memcpy(&value, data.data() + quad * 16 + word * 4, 4);
        return value;
    }
    void clear_vu() const { std::memset(data.data(), 0, data.size()); }

    // An UNPACK of `num` quadwords with the data it needs and a MARK behind it: the data went where the write cycle says and the MARK ran.
    void in_step(const char *what, std::uint32_t cycle, bool set_cycle, std::uint32_t num, std::uint32_t data_quads, std::size_t cut = 0) {
        ps2::vif::reset();
        clear_vu();
        feed(unit, stream(cycle, set_cycle, num, data_quads * 4, 0x1234), cut);
        char msg[160];
        std::snprintf(msg, sizeof msg, "%s: the MARK behind the data ran", what);
        check(ps2::vif::read(unit, 0x30) == 0x1234, msg, unit);
        std::snprintf(msg, sizeof msg, "%s: nothing waits for data", what);
        check((ps2::vif::read(unit, 0x00) & 3u) == 0, msg, unit);
        std::snprintf(msg, sizeof msg, "%s: the data was not run as commands (CYCLE unchanged)", what);
        check(ps2::vif::read(unit, 0x40) == (set_cycle ? cycle : 0u), msg, unit);
    }

    void resume_cycle() {
        ps2::vif::reset();
        clear_vu();
        // NUM=0 means 256 writes. WL=0, CL=2 takes just two input quadwords.
        const auto w = stream(0x0002, true, 0, 8, 0x4321);
        constexpr unsigned cut = 5;
        ps2::vif::transfer_words(unit, w.data(), cut);
        check(ps2::vif::read(unit, 0x80) == w[1] && ps2::vif::read(unit, 0x60) == (unit ? 256u : 0u),
              "partial UNPACK exposes CODE and unit-specific NUM", unit);
        ps2::state::Writer saved;
        ps2::vif::state(saved);
        // Two units with 22 words, DBF, stall and deferred-start flags, then a
        // vector length. A partial UNPACK has no deferred microprogram address.
        constexpr std::size_t unit_bytes = 22 * 4 + 3 + 4;
        check(saved.out.size() == 8 + 2 * unit_bytes + (cut - 1) * 4,
              "only the two VIF devices and pending words are saved", unit);
        ps2::vif::reset();
        ps2::state::Reader restored(saved.out.data(), saved.out.size());
        ps2::vif::state(restored);
        restored.require_end();
        ps2::vif::transfer_words(unit, w.data() + cut, static_cast<std::uint32_t>(w.size() - cut));
        check(ps2::vif::read(unit, 0x40) == 2 && ps2::vif::read(unit, 0x30) == 0x4321 &&
              quad_word(1, 3) == kData + 7 && quad_word(2, 0) == 0,
              "restored WL=0 takes only CL input quadwords before MARK", unit);
        feed(unit, {kStcycl | 0x0204, unpack_v4_32(4, 0), kData});
        ps2::vif::write(unit, 0x10, 1);
        clear_vu();
        feed(unit, stream(0, false, 4, 16, 0x33));
        check(ps2::vif::read(unit, 0x40) == 0x0204 && ps2::vif::read(unit, 0x30) == 0x33 &&
              quad_word(2, 0) == 0 && quad_word(4, 0) == kData + 8,
              "FBRST discards the partial command but preserves skipping", unit);
    }

    void mpg() {
        ps2::vif::reset();
        const auto size = static_cast<unsigned>(code.size());
        std::memset(code.data(), 0, size);
        code_changed();
        // NUM=0, starting at the last instruction: a split DMA crosses both
        // the code wrap and several page boundaries. Compare the entire store.
        std::vector<std::uint32_t> words{0x4A000000u | (size / 8 - 1)};
        for (unsigned i = 0; i < 512; ++i) words.push_back(kData + i);
        words.push_back(kMark | 0x5678u);
        std::vector<std::uint8_t> expected(size);
        for (unsigned cut : {13u, 0u, 131u}) {
            if (cut == 131) words[131] ^= 0x80000000u; // only the second page differs
            for (unsigned i = 0; i < 256; ++i)
                std::memcpy(expected.data() + ((size - 8 + 8 * i) % size), &words[1 + 2 * i], 8);
            feed(unit, words, cut);
            check(std::memcmp(expected.data(), code.data(), size) == 0 && ps2::vif::read(unit, 0x30) == 0x5678u,
                  "wrapped MPG, identical replay and single-page update", unit);
        }

        // Source and destination overlap: pair two reads pair one's new bytes.
        const std::uint32_t alias[] = {0x4A020002u, 1, 2, 3, 4};
        std::memcpy(code.data() + 4, alias, sizeof alias);
        code_changed();
        ps2::vif::transfer_words(unit, reinterpret_cast<const std::uint32_t *>(code.data() + 4), 5);
        check(!std::memcmp(code.data() + 16, alias + 1, 8) && !std::memcmp(code.data() + 24, alias + 1, 8),
              "aliased MPG keeps instruction order", unit);
    }

    void run() {
        // Before any STCYCL (CYCLE is 0 after power-on): the 8 words of a 2-quadword V4-32 UNPACK are data, not commands.
        in_step("first UNPACK before any STCYCL", 0, false, 2, 2);
        check(quad_word(0, 0) == kData && quad_word(0, 3) == kData + 3 && quad_word(1, 0) == kData + 4 && quad_word(1, 3) == kData + 7,
              "first UNPACK before any STCYCL: both quadwords written, in order", unit);
        check(quad_word(2, 0) == 0, "first UNPACK before any STCYCL: nothing written behind", unit);
        in_step("first UNPACK before any STCYCL, cut inside the data", 0, false, 2, 2, 4);

        // Repeat with NUM 91, including a cut inside the payload.
        in_step("NUM 91 before any STCYCL", 0, false, 91, 91);
        in_step("NUM 91 before any STCYCL, cut", 0, false, 91, 91, 100);

        // STCYCL 0 (CL 0, WL 0) sent by the game: the same as the state after power-on.
        in_step("STCYCL 0", 0x0000, true, 8, 8);
        check(quad_word(7, 0) == kData + 7 * 4, "STCYCL 0: eight quadwords written back to back", unit);

        // The cycle register is replaced by each STCYCL, not merged: 4,4, then 0 again.
        ps2::vif::reset();
        clear_vu();
        feed(unit, stream(0x0404, true, 4, 16, 1));
        feed(unit, stream(0x0000, true, 4, 16, 2));
        check(ps2::vif::read(unit, 0x30) == 2 && ps2::vif::read(unit, 0x40) == 0x0000, "STCYCL 4,4 then STCYCL 0: both UNPACKs in step", unit);

        // With the mask: the column register by write cycle, 1 2 3 4 4 4 4 4 for WL 0 (the layout that dma/vif/stcycl measures).
        ps2::vif::reset();
        clear_vu();
        feed(unit, stream(0x0000, true, 8, 32, 0x77, true));
        bool layout = true;
        for (std::uint32_t q = 0; q < 8; ++q) layout = layout && quad_word(q, 0) == (q < 4 ? q + 1 : 4);
        check(layout, "CYCLE 0 with all-column mask: 1 2 3 4 4 4 4 4", unit);
        check(ps2::vif::read(unit, 0x30) == 0x77, "CYCLE 0 with all-column mask: the MARK ran", unit);

        // CL 0 with WL above 0 is a filling write that takes no data (STCYCL 0x0500, STMASK, then UNPACK headers back to back,
        // each filling 6 quadwords from the column register). The next headers must run as commands, and the stream must be in step.
        for (std::uint32_t wl : {1u, 5u}) {
            ps2::vif::reset();
            clear_vu();
            std::vector<std::uint32_t> w = {kStcycl | (wl << 8), kStmask, 0xAAAAAAAAu, kStcol, 1, 2, 3, 4};
            for (std::uint32_t at : {1u, 0x5Bu, 0xB5u}) w.push_back(0x70060000u | at);  // S-32 with the mask, NUM 6, no data behind
            w.push_back(kMark | 0x55);
            feed(unit, w);
            char msg[120];
            std::snprintf(msg, sizeof msg, "CL 0 WL %u takes no data: the UNPACKs behind each other and the MARK ran", wl);
            check(ps2::vif::read(unit, 0x30) == 0x55 && (ps2::vif::read(unit, 0x00) & 3u) == 0, msg, unit);
            std::snprintf(msg, sizeof msg, "CL 0 WL %u takes no data: the quadwords hold the column values", wl);
            check(quad_word(1, 0) == 1 && quad_word(0x5B, 0) == 1 && quad_word(0xB5, 0) == 1 && quad_word(0xB5 + 4, 0) == (wl == 5 ? 4u : 1u), msg, unit);
        }

        // What must not change: a filling write (CL 1, WL 4) takes one quadword per cycle, a skipping write (CL 4, WL 2) takes one quadword per output
        // and leaves the other quadwords of each CL untouched.
        in_step("filling write CL 1 WL 4, NUM 8 takes 2 quadwords", 0x0401, true, 8, 2);
        in_step("filling write CL 1 WL 0, NUM 8 takes 1 quadword", 0x0001, true, 8, 1);
        in_step("skipping write CL 4 WL 2, NUM 4 takes 4 quadwords", 0x0204, true, 4, 4);
        check(quad_word(4, 0) == kData + 2 * 4 && quad_word(2, 0) == 0 && quad_word(3, 0) == 0,
              "skipping write CL 4 WL 2: quadwords 2 and 3 untouched, the third written at 4", unit);
        in_step("normal write CL 4 WL 4", 0x0404, true, 8, 8);
        resume_cycle();
        mpg();
    }
};

static_assert(ps2::vu::code_page_mask(0, 0) == 0);
static_assert(ps2::vu::code_page_mask(504, 16) == 3);
static_assert(ps2::vu::code_page_mask(16376, 8) == 0x80000000u);

constexpr unsigned entry = 0x1ff; // VU0 wraps after the first instruction
constexpr unsigned mpg = 0x4a020000u | entry, start = 0x14000000u | entry;
constexpr unsigned xtop = 0x800006bcu, xitop = xtop + 1;
constexpr unsigned end_nop = 0x400002ffu, nop = 0x2ffu;

void launch_vu0() {
    feed(0, {mpg, xitop | (1u << 16), end_nop, xtop | (2u << 16), nop,
             0x04000043u, start});
    const auto &a = vu::regs();
    check(a.vi[1] == 0x43 && a.vi[2] == 0 && a.tpc == 8,
          "VU0 sees only its own ITOP and wraps at 4 KiB", 0);
}

void reenter_vu0() {
    // ITOPS changes but XITOP must still see the last launch's latch.
    feed(0, {0x04000066u});
    auto &a = vu::regs();
    a.vi[1] = 0;
    vu::run(entry * 8);
    check(a.vi[1] == 0x43 && a.vi[2] == 0, "VU0 retains its launch latch", 0);
}

void stalled_dma(int unit) {
    const auto ch = 0x10008000u + unit * 0x1000u;
    const auto port = 0x10003800u + unit * 0x400u;
    const auto cis = 1u << unit;
    const std::uint32_t words[36]{0x80000000u, kMark | 0x19u}; // NOP+I, then MARK and NOPs
    std::memcpy(g_spr, words, sizeof words);
    dmac::reset();
    vif::reset();
    hw::irq = {};
    hw::write32(ch + 0x10, 0x80000000u); // SPR
    hw::write32(ch + 0x20, unit ? 9 : 5); // exceed the stalled FIFO
    hw::write32(ch, 0x101);
    check(vif::stalled(unit) && (hw::read32(ch) & 0x100) && !(hw::read32(hw::kDmacStat) & cis),
          "full VIF FIFO holds STR without DMA completion", unit);
    state::Writer saved;
    dmac::state(saved);
    vif::state(saved);
    for (auto action : {1u, 9u, 8u}) {
        dmac::reset();
        vif::reset();
        hw::write32(hw::kDmacStat, cis);
        state::Reader in(saved.out.data(), saved.out.size());
        dmac::state(in);
        vif::state(in);
        in.require_end();
        hw::write32(port + 0x10, action);
        check(!vif::stalled(unit) && !(hw::read32(ch) & 0x100) && (hw::read32(hw::kDmacStat) & cis),
              "FBRST releases the restored DMA", unit);
        check(hw::read32(port + 0x30) == (action == 8 ? 0x19u : 0u),
              "only cancel-stall consumes the queued MARK", unit);
    }
    hw::irq = {};
}

void control_ports(auto read_status) {
    for (const int unit : {0, 1}) {
        stalled_dma(unit);
        ps2::vif::reset();
        feed(unit, {0x09000000u, kMark | 0x5678u});
        check(ps2::vif::read(unit, 0x30) == 0x5678u,
              "unknown command preserves following MARK", unit);
    }
    vif::reset();
    feed(1, {0x06008000u, kMark | 0xa55au});
    check(read_status() == 2u && vif::read(1, 0x30) == 0xa55au,
          "EE mask and MARK controls remain observable", 1);
    feed(1, {0x06000000u});
    check(read_status() == 0, "MSKPATH3 releases the path", 1);
}

int result() {
    vif::reset();
    if (failed) { std::fprintf(stderr, "%d checks failed\n", failed); return 1; }
    std::puts("vif cycle: all checks passed");
    return 0;
}

} // namespace ps2::test::vif_cycle
