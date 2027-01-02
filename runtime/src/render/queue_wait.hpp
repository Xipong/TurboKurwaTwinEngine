#pragma once

#include <atomic>
#include <cstdint>
#include <climits>
#if defined(__linux__)
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <chrono>
#include <thread>
#endif

namespace ps2::queue_wait {

// A notification may race the transition to sleep. Compare the observed
// ticket atomically with the wait, then let the queue recheck its predicate.
inline void wait(std::atomic<std::uint32_t> &word, std::uint32_t seen, int timeout_ms) {
#if defined(__linux__)
    timespec limit{timeout_ms / 1000, static_cast<long>(timeout_ms % 1000) * 1000000L};
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(&word), FUTEX_WAIT_PRIVATE, seen,
              timeout_ms < 0 ? nullptr : &limit, nullptr, 0);
#elif defined(_WIN32)
    WaitOnAddress(&word, &seen, sizeof seen, timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms));
#else
    if (timeout_ms < 0) word.wait(seen);
    else if (timeout_ms && word.load() == seen) std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
}

inline void notify_one(std::atomic<std::uint32_t> &word) {
#if defined(__linux__)
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(&word), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
#elif defined(_WIN32)
    WakeByAddressSingle(&word);
#else
    word.notify_one();
#endif
}

inline void notify_all(std::atomic<std::uint32_t> &word) {
#if defined(__linux__)
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(&word), FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0);
#elif defined(_WIN32)
    WakeByAddressAll(&word);
#else
    word.notify_all();
#endif
}

} // namespace ps2::queue_wait
