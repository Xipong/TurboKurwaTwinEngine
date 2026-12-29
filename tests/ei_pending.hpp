#pragma once
// Adapted from exoteric33/ps2-native-recomp 82b8f2f8.
// MIT Copyright (c) 2026 Samir Nuri, exoteric33; see ../LICENSE.
// No game data: an interrupt that is pending when the program turns interrupts back on is taken at once, as on the console, not at
// the next preemption point some instructions later. A DMA queue kick calls EnableDmac(1) inside DI ... EI while channel 1's status bit is still set from a transfer that ended under
// the mask; on the console the handler runs at the EI, here it ran only later, after the kick had read the state the handler changes,
// and the kick then started an empty queue slot that never finished. The handler here is kHandlerReturn (it returns at once), so
// "taken" shows as the channel's status bit being cleared (the kernel acknowledges the channel before it runs the handlers).
#include "ee/hw.hpp"
#include "ee/kernel.hpp"
#include "ps2/cpu.hpp"
#include "ps2/generated.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
namespace hw = ps2::hw;

int failed = 0;
void check(bool ok, const char *message) {
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}

constexpr std::uint32_t kEie = 0x10000u, kIe = 0x1u;
constexpr std::uint32_t kCaller = 0x00100000u;  // where the "system call" instruction is said to be

void syscall_with(std::uint32_t n, std::uint32_t a0, std::uint32_t a1 = 0, std::uint32_t a2 = 0, std::uint32_t a3 = 0) {
    ps2::Cpu &c = ps2::g_cpu;
    c.r[3].sd[0] = n;
    c.r[4].sd[0] = a0;
    c.r[5].sd[0] = a1;
    c.r[6].sd[0] = a2;
    c.r[7].sd[0] = a3;
    c.pc = kCaller + 4;
    ps2::syscall(c, kCaller);
}

bool channel_pending(unsigned ch) { return (hw::dmac_pending() >> ch) & 1u; }

void wake_worker(ps2::Cpu &c, std::uint32_t, std::uint32_t) {
    const int interrupted = ps2::kernel::current_thread();
    syscall_with(0x33, c.r[5].w[0]); // WakeupThread asks for immediate rescheduling
    check(ps2::kernel::in_handler() && ps2::kernel::current_thread() == interrupted,
          "handler cannot switch away while caller's registers are parked");
    c.pc = ps2::kHandlerReturn;
}

void release_wait_thread() {
    namespace kernel = ps2::kernel;
    auto &c = ps2::g_cpu;
    kernel::start_main_thread(kCaller, 0, 0, 0);
    const int caller = kernel::current_thread();
    syscall_with(0x29, 0, 32); // ChangeThreadPriority(self)
    constexpr auto sema = 0x120000u, worker = sema + 64, status = worker + 64;
    ps2::fill_ram(sema, 0, 192);
    ps2::st32(sema + 4, 1); // max 1, initially empty
    syscall_with(0x40, sema);
    const auto sid = c.r[2].w[0];
    ps2::st32(worker + 4, kCaller + 0x100);
    ps2::st32(worker + 8, 0x130000);
    ps2::st32(worker + 12, 0x2000);
    ps2::st32(worker + 20, 8);
    syscall_with(0x20, worker);
    const int tid = c.r[2].sw[0];
    syscall_with(0x22, tid);
    check(tid > 0 && kernel::current_thread() == tid, "higher priority worker preempts its creator");
    c.r[16].d[1] = 0x1111;
    syscall_with(0x44, sid); // WaitSema
    check(kernel::current_thread() == caller, "empty semaphore blocks the worker");
    syscall_with(0x47, sid, status);
    check(ps2::ld32(status + 12) == 1, "one semaphore waiter before ReleaseWaitThread");

    c.r[16].d[1] = 0x2222;
    c.r[2].sd[0] = -999; // must be replaced in the caller's saved context
    syscall_with(0x2D, tid);
    check(kernel::current_thread() == tid && c.r[16].d[1] == 0x1111 && c.r[2].sd[0] == -418,
          "worker resumes with interrupted WaitSema result");
    syscall_with(0x32, 0); // SleepThread returns control to the caller
    check(kernel::current_thread() == caller && c.r[16].d[1] == 0x2222 && c.r[2].sd[0] == tid &&
          c.pc == ((kCaller + 4) | ps2::kUnwind), "caller recovers its ReleaseWaitThread result and continuation");
    syscall_with(0x47, sid, status);
    check(ps2::ld32(status + 12) == 0, "released worker has left the semaphore queue");
    syscall_with(0x42, sid);
    syscall_with(0x45, sid);
    check(c.r[2].w[0] == sid, "next signal remains available to PollSema");
    syscall_with(0x45, sid);
    check(c.r[2].sd[0] == -1, "one signal supplies exactly one permit");

    constexpr std::uint32_t handler = 0x00100200u;
    const std::uint16_t entries[] = {1};
    const ps2::UnitInfo unit{handler, 4, wake_worker, entries};
    ps2::register_units(&unit, 1);
    syscall_with(0x10, 2, handler, 0, tid);
    ps2::set_interrupts(c, false);
    hw::intc_raise(2);
    ps2::set_interrupts(c, true);
    check(kernel::current_thread() == caller && kernel::must_unwind() && c.r[16].d[1] == 0x2222,
          "EI restores caller and keeps a reschedule requested from inside the IRQ");
    kernel::service(c);
    check(kernel::current_thread() == tid && c.r[16].d[1] == 0x1111,
          "the next safe point switches to the worker woken by the handler");
    ps2::register_units(nullptr, 0);
}

void reuse_pending_alarm() {
    auto &c = ps2::g_cpu;
    syscall_with(0x18, 1, ps2::kHandlerReturn);
    const auto id = c.r[2].w[0];
    ps2::kernel::alarm_action(id)(); // due, but service has not run the callback
    syscall_with(0x19, id);
    syscall_with(0x18, 100, ps2::kHandlerReturn);
    check(c.r[2].w[0] == id, "cancelled alarm slot is reused");
    ps2::kernel::service(c);
    syscall_with(0x18, 100, ps2::kHandlerReturn);
    check(c.r[2].w[0] != id, "stale pending delivery did not consume the replacement alarm");
}

// Both layouts restore pending interrupts. A format that also records the
// polled latch must preserve an acknowledged VBlank independently of pending.
enum class SavedIntc { pending_only, pending_and_latch };

void restore_latch(SavedIntc layout) {
    constexpr std::uint32_t stat = 0x1000F000u, vblank = 1u << 2, timer = 1u << 9;
    hw::write32(stat, ~0u);
    hw::intc_set_mask(9, true);
    hw::intc_raise(2);
    hw::intc_ack(2);
    hw::intc_raise(9);
    check(hw::intc_pending() == timer && hw::read32(stat) == (timer | vblank),
          "acknowledged VBlank remains visible before saving while only the timer is pending");
    ps2::state::Writer saved;
    hw::state(saved);
    hw::write32(stat, ~0u);
    hw::intc_raise(3);
    ps2::state::Reader restore(saved.out.data(), saved.out.size());
    hw::state(restore);
    restore.require_end();
    const auto visible = layout == SavedIntc::pending_and_latch ? (timer | vblank) : timer;
    check(hw::intc_pending() == timer && hw::read32(stat) == visible,
          "restore keeps the timer deliverable and only the status bits stored in this layout");
    hw::write32(stat, vblank);
    check(hw::read32(stat) == timer, "guest W1C clears only the restored latch it names");
    ps2::state::Writer pending_only;
    hw::state(pending_only);
    hw::intc_raise(2);
    ps2::state::Reader legacy(pending_only.out.data(), pending_only.out.size());
    hw::state(legacy);
    legacy.require_end();
    check(hw::read32(stat) == timer, "a save without extra latched bits does not inherit later interrupts");
    hw::write32(stat, timer);
    check(!hw::read32(stat) && !hw::intc_pending(), "clearing the timer clears its latch and pending interrupt");
}

}  // namespace

int check_ei_pending(SavedIntc layout) {
    ps2::Cpu &c = ps2::g_cpu;
    hw::reset();
    c.cop0[12] = kEie | kIe;
    syscall_with(0x12, 1, ps2::kHandlerReturn, 0, 0);  // AddDmacHandler(1, handler, 0, 0)
    syscall_with(0x12, 2, ps2::kHandlerReturn, 0, 0);  // AddDmacHandler(2, handler, 0, 0)

    // 1. EI with a pending, unmasked channel: the handler runs inside set_interrupts
    c.cop0[12] = kIe;                 // DI
    hw::dmac_raise(1);                // the transfer ended while the channel was masked: CIS1 set
    hw::dmac_set_mask(1, true);       // EnableDmac(1), still under DI
    check(channel_pending(1), "channel 1 is pending under DI");
    ps2::set_interrupts(c, true);     // EI
    check(!channel_pending(1), "EI takes the pending channel 1 interrupt at once");

    // 2. EI with nothing pending changes nothing; DI then EI with the channel masked does not run it
    ps2::set_interrupts(c, false);
    hw::dmac_set_mask(1, false);
    hw::dmac_raise(1);
    ps2::set_interrupts(c, true);
    check(!channel_pending(1), "a masked channel is not pending");
    hw::dmac_set_mask(1, true);       // unmasked outside the kernel's view with interrupts on: taken at the next safe point, not here
    check(channel_pending(1), "unmasking alone does not run the handler");
    ps2::kernel::service(c);
    check(!channel_pending(1), "the next safe point takes it");

    // 3. MTC0 to Status that sets EIE takes it too
    ps2::set_interrupts(c, false);
    hw::dmac_raise(1);
    ps2::mtc0(c, 12, kEie | kIe);
    check(!channel_pending(1), "MTC0 Status with EIE takes the pending interrupt");

    // 4. a system call that leaves an interrupt pending and enabled returns with the unwind bit, so the caller's next
    //    instruction runs after the handler (ERET on the console)
    hw::dmac_set_mask(2, false);
    hw::dmac_raise(2);
    syscall_with(0x16, 2);            // EnableDmac(2) with interrupts on
    check((c.pc & ps2::kUnwind) != 0, "EnableDmac with the channel's status bit set returns through the dispatcher");
    check((c.pc & ~ps2::kUnwind) == kCaller + 4, "and goes on after the system call");
    c.pc &= ~ps2::kUnwind;
    ps2::kernel::service(c);
    check(!channel_pending(2), "where the handler runs");
    syscall_with(0x16, 2);
    check((c.pc & ps2::kUnwind) == 0, "with nothing pending a system call returns as before");

    // Local negative controls: EIE alone does not bypass IE/EXL/ERL.
    for (const auto status : {0u, kIe | 2u, kIe | 4u}) {
        c.cop0[12] = status;
        hw::dmac_raise(1);
        ps2::set_interrupts(c, true);
        check(channel_pending(1), "EI respects IE, EXL and ERL masks");
        ps2::mtc0(c, 12, kEie | kIe);
        check(!channel_pending(1), "MTC0 clearing exception masks drains the pending channel");
    }
    c.cop0[12] = kIe;
    hw::dmac_raise(1);
    ps2::mtc0(c, 9, kEie | kIe);
    check(channel_pending(1) && c.cop0[12] == kIe, "writing another COP0 register cannot enable delivery");
    hw::dmac_raise(2);
    hw::intc_set_mask(2, true);
    hw::intc_raise(2);
    c.pc = kCaller + 4;
    c.r[5].d[0] = 0x123456789ABCDEF0ull;
    c.r[5].d[1] = 0xFEDCBA9876543210ull;
    ps2::set_interrupts(c, true);
    check(!channel_pending(1) && !channel_pending(2) && !hw::intc_pending(),
          "one EI drains simultaneous DMAC and INTC pending causes");
    check(c.pc == kCaller + 4 && c.r[5].d[0] == 0x123456789ABCDEF0ull &&
          c.r[5].d[1] == 0xFEDCBA9876543210ull && c.cop0[12] == (kEie | kIe),
          "nested sentinel handlers restore caller PC, full-width register and status");

    check(!hw::intc_set_mask(32, true) && !hw::dmac_set_mask(32, true),
          "invalid mask shifts cannot alias a live channel");
    hw::intc_raise(34);
    hw::dmac_raise(33);
    hw::dmac_ack(17);
    check(!hw::intc_pending() && !hw::dmac_pending() && (hw::read32(0x1000E010u) & (1u << 17)),
          "out-of-range causes do not raise a valid interrupt or clear a DMAC mask bit");
    restore_latch(layout);
    release_wait_thread();
    reuse_pending_alarm();
    std::printf("ei pending: %d failed\n", failed);
    return failed ? 1 : 0;
}
