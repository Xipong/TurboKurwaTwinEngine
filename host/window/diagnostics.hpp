#pragma once
#include "frame_log.hpp"
#include "ps2/hitch.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

struct SDL_Window;
namespace ps2sound { class SoundPipe; }

namespace host_window {
// Supplied by the window owner.
void set_speed_title(const std::string &title);
bool key_card_open();

void window_stage(const char *name);
void start_window_watchdog();
void show_speed(const ps2sound::SoundPipe *pipe);
void report_presentation_statistics();
void report_presentation_settings(SDL_Window *window, int cap, int history_ticks = 0);

class WaitLog {
public:
    using Clock = std::chrono::steady_clock;
    bool on = false;
    void start();
    static double ms(Clock::time_point from);
    Clock::time_point mark() const { return on ? Clock::now() : Clock::time_point{}; }
    void graphics_pass(Clock::time_point begin, Clock::time_point end, bool waited);
    void emulation_frame(double post_ms, double sound_ms);

private:
    Clock::time_point since;
    double post = 0, sound = 0, seen_working = 0, seen_idle = 0;
    std::atomic<double> working{0}, idle{0};
    std::uint32_t frames = 0;
};
extern WaitLog g_waits;
extern FrameLog g_frame_log;

// End pacing before waking the graphics thread or emitting adapter traces.
// A trace alone needs only the two publication timestamps.
struct FrameTiming {
    using Clock = WaitLog::Clock;
    const bool hitch = ps2::hitch::on();
    const bool logging = hitch || g_frame_log || g_waits.on;
    const Clock::time_point start = logging ? Clock::now() : Clock::time_point{};
    Clock::time_point begin{}, end{};
    void paced();
    void report(std::uint64_t source) const;

private:
    double post_ms{}, sound_ms{};
};
} // namespace host_window
