#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace ps2::scene_source {
using Vector = std::array<float,4>;
using Matrix = std::array<Vector,4>;
using Basis = std::array<Vector,3>;

// Every visual owner uses the EE clock. A presentation deadline is never an
// animation timestamp; the host maps its paced clock onto this time domain.
struct VisualTime {
    std::uint64_t epoch{};
    std::int64_t time_ns{-1};
    explicit operator bool() const noexcept {return epoch && time_ns>=0;}
    bool operator==(const VisualTime &) const = default;
};
// VisualClock supports at most two EE periods behind the current publication
// (one normal delay plus one early-anchor period). Owners retain discrete
// events over that window and its predecessor. In-flight publications keep
// their immutable event data independently of later source compaction.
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

struct Camera {
    std::uint64_t identity{};   // opaque camera binding
    std::uint64_t generation{}; // reset, context rebinding or authored cut
    std::uint64_t sample{};     // one completed source camera publication
    Matrix view{};             // world -> camera
    Matrix projection{};       // camera -> GS homogeneous
    // Authored right-handed camera-world columns: normalize(up x forward),
    // normalize(forward) x right, normalize(forward), each with W=0. The
    // camera looks along +Z. The view transposes these columns and forms
    // -R^T*eye; the owner then adds bias X/Y to view translation.
    Basis axes{};
    // Exact fourth source-matrix column, including the original EE add of
    // position + offset after shake. Source rounding/grouping is preserved
    // in view and projection; they are the endpoint equivalence oracle.
    Vector eye{};
    Vector bias_zoom{};        // camera-space X/Y bias, source zoom, reserved zero
    VisualTime time{};
    bool operator==(const Camera &) const = default;
};

inline bool finite(const Vector &v) noexcept {
    for(const auto f:v) if(!std::isfinite(f))return false;
    return true;
}
template<std::size_t N>
inline bool finite(const std::array<Vector,N> &m) noexcept {
    for(const auto &v:m) if(!finite(v))return false;
    return true;
}
} // namespace ps2::scene_source
