#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <optional>

namespace ps2::queue_wait {

// Both sides add counters. Only the render owner ends a sampling interval.
struct QueueStats {
    std::atomic<std::uint64_t> posts{}, publishes{}, bytes{}, sleeps{}, sleep_us{}, notifies{}, full_waits{}, full_us{};
    std::optional<std::uint64_t> baseline;

    struct Rates {
        double posts, publishes, mib, sleeps, sleep_ms, notifies, stalls, stall_ms;
    };

    std::optional<Rates> sample(std::uint64_t now_us) {
        const auto elapsed = baseline ? now_us - *baseline : 0;
        if (baseline && elapsed < 2'000'000) return {};
        baseline = now_us;
        const double scale = elapsed ? 1'000'000.0 / elapsed : 0.0;
        const auto rate = [scale](auto &value) { return value.exchange(0, std::memory_order_relaxed) * scale; };
        Rates result{rate(posts), rate(publishes), rate(bytes) / 1048576.0,
                     rate(sleeps), rate(sleep_us) / 1000.0, rate(notifies),
                     rate(full_waits), rate(full_us) / 1000.0};
        if (!elapsed) return {}; // Discard the partial interval before the baseline.
        return result;
    }

    void report(std::uint64_t now_us) {
        if (auto r = sample(now_us))
            std::fprintf(stderr, "[queue render] per second: posts %.0f (published %.0f times), MB %.1f, "
                         "consumer sleeps %.0f (%.0f ms asleep), wakes sent %.0f, producer stalls %.0f (%.0f ms)\n",
                         r->posts, r->publishes, r->mib, r->sleeps, r->sleep_ms, r->notifies, r->stalls, r->stall_ms);
    }
};

} // namespace ps2::queue_wait
