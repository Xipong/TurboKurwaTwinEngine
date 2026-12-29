#pragma once

// Two owners exercise wraparound, grouped publication, backpressure and
// wakeups without the GPU. Each adapter validates its own payload format.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>

namespace queue_stress {

inline std::uint8_t pattern(std::uint32_t n, std::uint32_t i) {
    return static_cast<std::uint8_t>(n * 131u + i * 7u + (i >> 8));
}

enum class Read { empty, marker, valid, invalid };

template<class Ring>
int check_wake(std::size_t capacity) {
    Ring empty;
    empty.start(capacity);
    // A settings change before the consumer arms its wait is not a ring entry.
    const auto ticket = empty.wake_ticket();
    empty.wake();
    const auto start = std::chrono::steady_clock::now();
    empty.wait_for_work(1000, ticket);
    return std::chrono::steady_clock::now() - start > std::chrono::milliseconds(500);
}

template<class Ring, class Emit, class Consume>
int run(std::size_t capacity, std::uint32_t messages, std::uint32_t seed, Emit emit, Consume consume) {
    Ring ring;
    ring.start(capacity);
    std::atomic<bool> done{false};
    unsigned errors = 0, lost = 0, sleeps = 0;

    std::thread consumer([&] {
        std::mt19937 rng(seed * 7 + 1);
        std::uint32_t expect = 0;
        while (expect < messages) {
            const auto ticket = ring.wake_ticket();
            const auto result = consume(ring, expect);
            if (result == Read::empty) {
                const auto t0 = std::chrono::steady_clock::now();
                ring.wait_for_work(2000, ticket);
                ++sleeps;
                if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(100) && ++lost == 4) {
                    std::fprintf(stderr, "consumer missed four wakes at message %u\n", expect);
                    std::_Exit(1);
                }
                continue;
            }
            if (result == Read::marker) continue;
            if (result == Read::invalid && ++errors <= 5)
                std::fprintf(stderr, "wrong message at %u\n", expect);
            ++expect;
            if (rng() % 4096 == 0) std::this_thread::sleep_for(std::chrono::microseconds(rng() % 3000));
        }
        done.store(true);
    });

    std::thread waker([&] {
        while (!done.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            ring.wake();
        }
    });

    std::mt19937 rng(seed);
    for (std::uint32_t n = 0; n < messages; ++n) {
        const bool hold = rng() % 64 == 0;
        emit(ring, n, hold, rng);
        if (rng() % 16 == 0) ring.flush();
        if (rng() % 1024 == 0) {
            ring.flush();
            std::this_thread::sleep_for(std::chrono::microseconds(rng() % 200));
        }
    }
    ring.flush();
    consumer.join();
    waker.join();
    std::printf("capacity %zu, %u messages: %u wrong, %u consumer sleeps, %u lost wake-ups\n",
                capacity, messages, errors, sleeps, lost);
    return errors || lost;
}

} // namespace queue_stress
