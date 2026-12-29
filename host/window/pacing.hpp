#pragma once
#include "simulation_clock.hpp"
#include <chrono>
#include <cstdint>

namespace host_window {
// Supplied by the adapter. Device removal can happen during a wait, so the
// clock rechecks the live device even after starting an audio frame.
bool audio_active();
bool audio_full(double ceiling_ms);
double audio_seconds();
double queued_ms();
void begin_audio_frame(double started);
void finish_audio_frame(double started, double finished);

extern host_simulation::Clock g_simulation_clock;
struct TimedSourcePost {
    using Clock=std::chrono::steady_clock;
    std::uint64_t source;
    bool pal;
    void (*publish)();
    bool measure;
    Clock::time_point &begin, &end;
    void post(std::uint64_t target, std::uint64_t frequency) const;
};
void wait_until(std::uint64_t target, std::uint64_t frequency);
void pace(const TimedSourcePost &source, decltype(&wait_until) wait = wait_until);
}
