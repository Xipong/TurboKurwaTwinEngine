#pragma once
#include <cstdint>
#include <functional>
// No host pacing or EE execution in this BDEC-only fixture.
namespace ps2 {
inline std::uint64_t frames_run() { return 0; }
inline std::uint64_t scheduled_at(int) { return UINT64_MAX; }
inline std::uint64_t now() { return 0; }
inline void schedule(int, std::uint64_t, std::function<void()>) {}
}
