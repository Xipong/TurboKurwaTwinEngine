#pragma once
#include "ps2/cpu.hpp"
#include <bit>
#include <cstdint>

namespace ps2::kernel {
enum Status { kRun = 1, kReady = 2, kWait = 4, kSuspend = 8, kWaitSuspend = 12, kDormant = 16 };
enum WaitType : int { kWaitNone, kWaitSleep, kWaitSema, kWaitVoiceTransfer, kWaitSifServer };

inline bool waiting_for_device(const auto &thread) {
    return (thread.status == kWait || thread.status == kWaitSuspend) &&
           (thread.wait == kWaitVoiceTransfer || thread.wait == kWaitSifServer);
}

// Keep the full unsigned SIF service ID in the scheduler's signed ID slot.
constexpr int server_wait_id(std::uint32_t sid) { return std::bit_cast<int>(sid); }

// The return value permits a fast exit when no device waiters remain.
// A different registered service must not consume anyone else's wakeup.
inline bool wake_device_waiters(auto &threads, WaitType type, int id, auto release) {
    bool pending = false;
    for (auto &[key, thread] : threads) {
        if (!waiting_for_device(thread)) continue;
        if (thread.wait == type && thread.wait_id == id) release(thread);
        else pending = true;
    }
    return pending;
}

// The console profile uses screen type in bits 1..2 and the extended
// language flag, version and language number only for nonzero languages.
constexpr std::uint32_t console_profile(bool wide, unsigned language) noexcept {
    language &= 31u;
    return (wide ? 2u << 1 : 0u) |
           (language ? (1u << 4) | (2u << 13) | (language << 16) : 0u);
}

struct VSyncFlag {
    std::uint32_t flag{}, data{};
    void signal(auto store_word, auto store_doubleword, auto status) {
        if (!flag) return;
        store_word(flag, 1u);
        if (data) store_doubleword(data, status());
        *this = {};
    }
};

// Checked, synchronous calls borrow the live CPU. A scheduler context
// intentionally omits caller-saved state, so keep the entire ABI here.
// Only validated returns restore registers. The call's time remains charged.
struct GuestFrame {
    Cpu &cpu;
    const Cpu saved;
    explicit GuestFrame(Cpu &c) : cpu(c), saved(c) {}

    bool returned(std::uint32_t continuation, int reserve) const {
        return cpu.pc == continuation && cpu.budget >= 0 && cpu.budget < saved.budget &&
               saved.budget - cpu.budget <= reserve && cpu.r[29].w[0] == saved.r[29].w[0] &&
               cpu.cop0[12] == saved.cop0[12];
    }
    void resume(std::uint32_t continuation) const {
        const auto charged = cpu.budget;
        cpu = saved;
        cpu.pc = continuation;
        cpu.budget = charged;
    }
};

// A handler owns the live registers. Retain requests made by its syscalls
// until the interrupted thread has been restored.
inline bool begin_reschedule(bool in_handler, bool &pending) noexcept {
    pending = in_handler;
    return !in_handler;
}

} // namespace ps2::kernel
