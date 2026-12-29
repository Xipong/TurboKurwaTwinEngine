#include "ee/kernel_events.hpp"
#include "ps2/cop2.hpp"
#include "ps2/ee_interrupts.hpp"
#include "ps2/state_stream.hpp"

#include <map>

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

    // Kernel delivery clears the pending bit, but the poller still owns
    // its latch. Keep a second, pending interrupt across the same reload.
    ps2::hw::InterruptRegisters irq{0x30, 0x70, 0x30, 0x20002};
    irq.acknowledge_intc(4);
    ps2::state::Writer out;
    irq.state(out);
    irq = {};
    ps2::state::Reader in(out.out.data(), out.out.size());
    irq.state(in);
    in.require_end();
    if (irq.read_intc(false) != 0x20 || irq.read_intc(true) != 0x30) return 12;
    if (irq.intc_mask != 0x70 || irq.dmac_stat != 0x20002) return 13;
    irq.clear_intc(0x10);
    if (irq.read_intc(true) != 0x20 || irq.intc_stat != 0x20) return 14;

    // A server registration releases only that SID. The high bit is
    // significant, and a suspended waiter still owns its wakeup.
    struct Waiter { int status; WaitType wait; int wait_id; };
    constexpr int high = server_wait_id(0x80000007u), low = server_wait_id(7);
    std::map<int, Waiter> threads{
        {1, {kWait, kWaitSifServer, high}}, {2, {kWaitSuspend, kWaitSifServer, low}},
        {3, {kWait, kWaitVoiceTransfer, 0}}, {4, {kDormant, kWaitSifServer, high}},
    };
    const auto release = [](Waiter &t) { t.wait = kWaitNone; };
    if (!wake_device_waiters(threads, kWaitSifServer, high, release)) return 15;
    if (threads.at(1).wait != kWaitNone || threads.at(2).wait != kWaitSifServer ||
        threads.at(3).wait != kWaitVoiceTransfer || threads.at(4).wait != kWaitSifServer) return 16;
    if (!wake_device_waiters(threads, kWaitVoiceTransfer, 0, release) || threads.at(3).wait != kWaitNone) return 17;
    if (wake_device_waiters(threads, kWaitSifServer, low, release) || threads.at(2).wait != kWaitNone) return 18;

    // VI24 belongs to the saved CPU. Only writing CMSAR1 starts a program,
    // and restoring the launch latch must not submit that work a second time.
    ps2::Cpu first{}, second{};
    unsigned starts = 0, address = 0;
    const auto launch = [&](unsigned pc) { ++starts; address = pc; };
    ps2::cop2::write(first, 24, ~0u, launch);
    ps2::cop2::write(first, 27, 0xffff1234u, launch);
    if (starts || ps2::cop2::read(first, 24) != 0xc0c || ps2::cop2::read(second, 24)) return 19;
    ps2::cop2::write(first, 31, 0xcafe0123u, launch);
    if (starts != 1 || address != 0x918 || ps2::cop2::read(second, 31)) return 20;
    ps2::state::Writer saved;
    saved.pod(first);
    first = {};
    if (ps2::cop2::read(first, 24) || ps2::cop2::read(first, 31)) return 21;
    ps2::state::Reader restore(saved.out.data(), saved.out.size());
    restore.pod(first);
    restore.require_end();
    if (starts != 1 || ps2::cop2::read(first, 24) != 0xc0c || ps2::cop2::read(first, 27) != 0x1234 ||
        ps2::cop2::read(first, 31) != 0x123) return 22;
}
