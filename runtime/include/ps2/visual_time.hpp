#pragma once
#include <cstdint>

namespace ps2::scene_source {
// Every visual owner uses the EE clock. A presentation deadline is never an
// animation timestamp; the host maps its paced clock onto this time domain.
struct VisualTime {
    std::uint64_t epoch{};
    std::int64_t time_ns{-1};
    explicit operator bool() const noexcept {return epoch && time_ns>=0;}
    bool operator==(const VisualTime &) const = default;
};
// Default history for 60 Hz sources covers the normal delay and one
// early-anchor period. In-flight views retain their own intervals.
inline constexpr std::int64_t nominal_tick_ns=16'666'667;
inline constexpr std::int64_t visual_history_ns=2*nominal_tick_ns;
inline std::int64_t source_time_ns(std::uint64_t cycles,std::uint64_t cycles_per_second) noexcept {
    constexpr std::uint64_t second=1'000'000'000;
    if(!cycles_per_second || cycles_per_second>UINT64_MAX/second)return -1;
    const auto fraction=(cycles%cycles_per_second)*second/cycles_per_second;
    const auto seconds=cycles/cycles_per_second;
    return seconds>(INT64_MAX-fraction)/second ? -1 : std::int64_t(seconds*second+fraction);
}

// Published by the EE after the source's ordered world work. Presentation may
// choose, repeat, or retire images of this source without changing its time.
template<class Token> struct SourceFrame {
    Token token{};
    std::uint32_t epoch{};
    std::int64_t time_ns{-1};
    std::int64_t host_time_ns{};
    std::int64_t period_ns{nominal_tick_ns};
    // Actual source publication edge. The paced host_time_ns can be in the
    // future and must never be used to measure source handoff latency.
    std::int64_t ready_ns{};
};
} // namespace ps2::scene_source
