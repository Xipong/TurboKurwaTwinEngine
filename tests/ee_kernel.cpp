#include "ee/kernel_events.hpp"

using namespace ps2::kernel;

static_assert(console_profile(false, 0) == 0);
static_assert(console_profile(true, 0) == 4);
static_assert(console_profile(true, 1) == 0x14014);
static_assert(console_profile(false, 32) == 0);

int main() {
    bool pending = false;
    if (begin_reschedule(true, pending) || !pending) return 1;
    if (begin_reschedule(true, pending) || !pending) return 2;
    if (!begin_reschedule(false, pending) || pending) return 3;

    // SetVSyncFlag delivers the word before reading CSR, at most once.
    VSyncFlag vsync{0x100, 0x108};
    int writes = 0, reads = 0;
    bool valid = true;
    const auto signal = [&] {
        vsync.signal(
            [&](auto address, auto value) {
                valid &= address == 0x100 && value == 1;
                ++writes;
            },
            [&](auto address, auto value) {
                valid &= address == 0x108 && value == 0x123456789abcdef0ull && writes == 1 && reads == 1;
                ++writes;
            },
            [&] {
                valid &= writes == 1;
                ++reads;
                return 0x123456789abcdef0ull;
            });
    };
    signal();
    signal();
    if (!valid || writes != 2 || reads != 1 || vsync.flag || vsync.data) return 4;
    vsync = {0, 0x108};
    signal();
    if (writes != 2 || reads != 1) return 5;
    vsync = {0x100, 0};
    signal();
    if (!valid || writes != 3 || reads != 1 || vsync.flag) return 6;

    // A guest call must consume cycles, return on the same stack and
    // leave the interrupt status intact. Restore all caller registers.
    ps2::Cpu cpu{};
    cpu.budget = 100;
    cpu.r[29].w[0] = 4096;
    cpu.cop0[12] = 1;
    cpu.vu0.tpc = 8;
    const GuestFrame frame(cpu);
    cpu.pc = 4;
    if (frame.returned(4, 10)) return 7;
    cpu.budget = 90;
    if (!frame.returned(4, 10) || frame.returned(4, 9) || frame.returned(8, 10)) return 8;
    cpu.cop0[12] = 0;
    if (frame.returned(4, 10)) return 9;
    cpu.cop0[12] = 1;
    cpu.r[29].w[0] -= 16;
    if (frame.returned(4, 10)) return 10;
    cpu.vu0.tpc = 0;
    frame.resume(12);
    if (cpu.pc != 12 || cpu.budget != 90 || cpu.r[29].w[0] != 4096 || cpu.vu0.tpc != 8) return 11;
}
