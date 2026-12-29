// Imported/adapted from exoteric33/ps2-native-recomp 82b8f2f8.
// MIT Copyright (c) 2026 Samir Nuri, exoteric33; see ../LICENSE.
// A bank becomes visible in SPU RAM when accepted. Its DMA completion,
// IRQA on consumption and eventual stereo output have distinct clocks.
// Build: ninja ps2admaprogresstest, run build/.../ps2admaprogresstest (prints "adma progress: 0 failed").
#include "iop/iop_hw.hpp"
#include "iop/iop.hpp"
#include "iop/spu2.hpp"

#include <cstdio>
#include <vector>

namespace {
namespace iop = ps2::iop;
namespace hw = ps2::iop::hw;
namespace spu2 = ps2::iop::spu2;

int failed = 0;
void check(bool ok, const char *message, unsigned got) {
    if (!ok) {
        ++failed;
        std::fprintf(stderr, "FAIL: %s (got 0x%X)\n", message, got);
    }
}

constexpr std::uint32_t kSpu2 = 0x1F900000u;
constexpr std::uint32_t kMadr[] = {0x1F8010C0u, 0x1F801500u};
constexpr std::uint32_t kDicr[] = {0x1F8010F4u, 0x1F801574u};
constexpr std::uint32_t kDone[] = {1u << 28, 1u << 24};
constexpr std::uint32_t kIStat = 0x1F801070u, kSpuIrq = 1u << 9;
constexpr std::uint64_t kSampleEeCycles = 294'912'000 / 48'000;  // one stereo sample of the chip in EE cycles
constexpr std::uint32_t kBuffer = 0x20000;
std::vector<std::int16_t> pcm;

void reg(std::uint32_t offset, std::uint32_t value) { spu2::write(kSpu2 + offset, value, 2); }
// The IOP consumes events strictly before its run target. Stop on a tick
// and then advance a single IOP cycle to distinguish schedule(now()) from
// synchronous completion and from even a one-cycle DMA delay.
void before_tick(unsigned frame) {
    const auto at = frame * kSampleEeCycles / iop::kClockDivider;
    const auto now = iop::cycles();
    if (at < now) return check(false, "missed sample boundary", frame);
    iop::run((at - now) * iop::kClockDivider);
}
void service() { iop::run(iop::kClockDivider); }

void reset_stream() {
    iop::reset();
    pcm.clear();
    auto *data = reinterpret_cast<std::uint16_t *>(iop::g_ram + kBuffer);
    // Each half has distinct 256-sample left and right ramps.
    for (unsigned i = 0; i < 2048; ++i) data[i] = static_cast<std::uint16_t>(0x100 * (i / 256 + 1) + i % 256);
}

void transfer(unsigned core, unsigned blocks, std::uint32_t source = kBuffer) {
    hw::write(kMadr[core] + 4, (blocks << 16) | 16u, 4);
    hw::write(kMadr[core], source, 4);
    hw::write(kMadr[core] + 8, 0x01000201u, 4);
}

void check_channel(unsigned core, unsigned accepted, bool active, bool done) {
    const auto madr = hw::read(kMadr[core], 4);
    const auto chcr = hw::read(kMadr[core] + 8, 4);
    const auto dicr = hw::read(kDicr[core], 4);
    check(madr == kBuffer + accepted * 1024, "MADR tracks accepted halves", madr);
    check(bool(chcr & 0x01000000u) == active, "channel start bit", chcr);
    check(bool(dicr & kDone[core]) == done, "DMA completion flag", dicr);
}

void check_bank(unsigned core, unsigned slot, unsigned half) {
    const auto *ram = spu2::ram() + 0x2000 + core * 0x400 + slot;
    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned n = 0; n < 256; ++n) {
            const unsigned expected = 0x100 * (2 * half + side + 1) + n;
            if (ram[side * 512 + n] != expected)
                return check(false, side ? "right RAM plane" : "left RAM plane", ram[side * 512 + n]);
        }
    }
}

void arm_irqs(unsigned address0, unsigned address1) {
    hw::write(kIStat, ~kSpuIrq, 4);
    for (unsigned core = 0; core < 2; ++core) {
        const auto base = core * 0x400;
        reg(base + 0x19A, 0x8000);  // clear the previous core latch
        reg(base + 0x19C, 0);
        reg(base + 0x19E, core ? address1 : address0);
        reg(base + 0x19A, 0x8040);
    }
}

void check_irqs(unsigned expected, const char *message) {
    const auto info = spu2::read(kSpu2 + 0x7C2u, 2);
    const auto stat = hw::read(kIStat, 4);
    check(info == expected, message, info);
    check(bool(stat & kSpuIrq) == bool(expected), "IOP SPU interrupt line", stat);
}

int mixed(int sample) { return ((sample * 32767 >> 15) * 32766) >> 15; }

// One 1 KiB refill consists of a 256-frame left plane followed by right.
// Verify each half, the onset and the two successive Q15 gain stages.
void check_pcm(unsigned halves, unsigned start = 256 - 32, int first_left = 0x100, int first_right = 0x200) {
    unsigned first = 0;
    while (first < pcm.size() && pcm[first] == 0) ++first;
    check(first == start * 2, "first stereo sample", first);
    if (pcm.size() < first + halves * 512) {
        check(false, "truncated playback", pcm.size());
        return;
    }
    for (unsigned i = 0; i < halves * 512; ++i) {
        const int sample = 256 * (2 * (i / 512) + 1 + (i & 1)) + ((i / 2) % 256);
        const int expected = mixed(i == 0 ? first_left : i == 1 ? first_right : sample);
        if (pcm[first + i] != expected) {
            check(false, "stereo PCM mismatch at sample", i);
            return;
        }
    }
    for (unsigned i = first + halves * 512; i < pcm.size(); ++i)
        if (pcm[i]) { check(false, "unexpected audio beyond owned halves", i); return; }
}

void test_refill() {
    reset_stream();
    reg(0x19A, 0x8000);
    reg(0x1B0, 1);
    transfer(0, 64);
    // The first service batch starts at slot 32. Only the half beginning
    // at 256 is free until the initial 224 frames of silence drain.
    const auto *ram = spu2::ram();
    check_channel(0, 1, true, false);
    check_bank(0, 256, 0);
    check(!ram[0x2000] && !ram[0x2200], "current half left untouched", ram[0x2000]);
    // Different SIMD groups and different IRQ owners. The right plane must
    // be observed even with no matching left IRQA in that group.
    arm_irqs(0x2117, 0x2303);
    before_tick(224);
    check_channel(0, 1, true, false);
    service();
    check_channel(0, 2, true, false);
    check_bank(0, 0, 1);
    check_bank(0, 256, 0);
    before_tick(256);
    check_irqs(0, "queued input does not interrupt before it is read");
    service();
    check_irqs(12, "input IRQA on left and right");
    for (unsigned n = 0; n < 32; ++n) {
        const unsigned l = 0x100 + n, r = 0x200 + n;
        check(ram[0x100 + n] == l && ram[0x300 + n] == r, "raw stereo input rings", n);
        check(ram[0x900 + n] == mixed(l) && ram[0xB00 + n] == mixed(r), "mixed stereo output rings", n);
    }
    // Output writes are independently visible to both IRQ comparators,
    // including the silent dry bus when no voices are active.
    arm_irqs(0x1200 + 288 + 7, 0xA00 + 288 + 31);
    before_tick(288);
    check_irqs(0, "output rings have not reached the next batch");
    service();
    check_irqs(12, "IRQA on dry and mixed output rings");
    before_tick(480);
    check_channel(0, 2, true, false);
    service();
    check_channel(0, 3, true, false);
    check_bank(0, 256, 2);
    before_tick(736);
    check_channel(0, 3, true, false);
    service();
    check_channel(0, 4, false, true);
    check_bank(0, 0, 3);
    before_tick(1344);
    check_pcm(4);

    // Non-streaming DMA writes immediately and posts its done job for now.
    reg(0x1B0, 0);
    reg(0x1A8, 0);
    reg(0x1AA, 0x8000);
    hw::write(kDicr[0], kDone[0], 4);
    transfer(0, 4);
    check(ram[0x8000] == 0x100 && ram[0x807F] == 0x17F, "plain DMA copies immediately", ram[0x807F]);
    check(hw::read(kMadr[0] + 8, 4) & 0x01000000u, "plain DMA completion queued", hw::read(kMadr[0] + 8, 4));
    service();
    check(!(hw::read(kMadr[0] + 8, 4) & 0x01000000u), "plain DMA finishes now", hw::read(kMadr[0] + 8, 4));
    check(hw::read(kDicr[0], 4) & kDone[0], "plain DMA completion flag", hw::read(kDicr[0], 4));
}

void test_aligned_start() {
    reset_stream();
    reg(0x1B0, 1);
    before_tick(256);
    // Already aligned means a full half of lead, not zero. A single
    // accepted piece is visible before the done job can be dispatched.
    transfer(0, 16);
    check_bank(0, 0, 0);
    check_channel(0, 1, true, false);
    service();
    check_channel(0, 1, false, true);
    // A guest RAM edit after acceptance must reach playback. This also
    // exercises the vectorized consumer with no interrupt forcing a scalar read.
    reg(0x1A8, 0);
    reg(0x1AA, 0x2000);
    reg(0x1AC, 0x1234);
    reg(0x1AA, 0x2200);
    reg(0x1AC, 0x2345);
    before_tick(800);
    check_pcm(1, 224 + 256, 0x1234, 0x2345);
}

void test_reboot(unsigned core) {
    reset_stream();
    reg(core * 0x400 + 0x1B0, 1u << core);
    transfer(core, 32);
    check_channel(core, 1, true, false);
    check_bank(core, 256, 0);
    iop::soft_reset();

    // Reuse the channel before the next refill. The old second half must
    // neither reach SPU RAM nor post a completion against the new CHCR.
    transfer(core, 32, kBuffer + 2048);
    check_channel(core, 2, true, false);
    before_tick(224);
    service();
    check_channel(core, 3, true, false);
    check_bank(core, 0, 2);
    check_bank(core, 256, 0);
    before_tick(480);
    service();
    check_channel(core, 4, false, true);
    check_bank(core, 256, 3);
    check_pcm(1);  // the first half was already accepted before reboot
}

void test_stop() {
    reset_stream();
    reg(0x400 + 0x1B0, 2);
    transfer(1, 64);
    check_channel(1, 1, true, false);
    check_bank(1, 256, 0);
    arm_irqs(0x271F, 0x2504);
    before_tick(256);
    check_irqs(0, "core 1 input not yet read");
    service();
    check_irqs(12, "core 1 input reaches both IRQ comparators");
    before_tick(512);
    check_channel(1, 3, true, false);
    check_bank(1, 256, 2);
    hw::write(kMadr[1] + 8, 0, 4);
    before_tick(1536);
    // Already owned samples drain. The fourth half must not be accepted.
    check_pcm(3);
    check_channel(1, 3, false, false);
    hw::dma_progress(7, 0x1234);
    hw::dma_progress(14, 0x1234);
    check_channel(1, 3, false, false);
}
}

int main() {
    spu2::set_sink([](const std::int16_t *data, std::size_t frames) {
        pcm.insert(pcm.end(), data, data + frames * 2);
    });
    test_refill();
    test_aligned_start();
    test_stop();
    test_reboot(0);
    test_reboot(1);
    spu2::set_sink({});
    std::printf("adma progress: %d failed\n", failed);
    return failed ? 1 : 0;
}
