#include "pacing.hpp"
#include "platform.hpp"
#include "presentation.hpp"
#include "simulation_wait.hpp"
#include "ps2/os.hpp"
#include "ps2/at1_hitch_history.hpp"
#include <cstdio>
#include <string>
#include <thread>

namespace host_window {

host_simulation::Clock g_simulation_clock;
// Uncapped simulation skips audio and clock waits independently of the display cap.
static bool no_limit() {
    static const bool on = [] {
        const std::string value = ps2::os::env("PS2_NO_LIMIT");
        const bool set = !value.empty() && value != "0";
        if (set) std::fprintf(stderr, "[pace] PS2_NO_LIMIT is set: the game runs with no speed limit; the sound plays out of step\n");
        return set;
    }();
    return on;
}

// Keep the SDL performance-counter deadline; avoid the coarse Windows sleep
// quantum on the long part of the wait when a high-resolution timer is available.
void wait_until(std::uint64_t target, std::uint64_t frequency) {
#ifdef _WIN32
    if (host_simulation::try_wait_for_windows_deadline(target, frequency, SDL_GetPerformanceCounter)) return;
#endif
    host_simulation::wait_for_deadline_fallback(target, frequency, SDL_GetPerformanceCounter,
                                               SDL_Delay, std::this_thread::yield);
}

void TimedSourcePost::post(std::uint64_t target, std::uint64_t frequency) const {
    const auto natural = frequency ? host_simulation::observe_deadline(target, frequency,
        SDL_GetPerformanceCounter, Clock::now) : Clock::now();
    const auto nominal = std::chrono::ceil<Clock::duration>(std::chrono::seconds(1)) /
                         host_simulation::Clock::source_hz(pal);
    host_presentation::source_stamp = {source,natural,nominal};
    if (measure) begin = Clock::now();
    {
        const ps2::hitch_history::Scope post("source-post", "ee", source);
        publish();
    }
    if (measure) end = Clock::now();
}
void pace(const TimedSourcePost &source, decltype(&wait_until) wait_for_edge) {
    if (no_limit()) {
        source.post(0, 0);
        return;
    }
    const bool steer = g_simulation_clock.steer_audio(audio_active(),
        audio_full(host_simulation::Clock::audio_ceiling_ms));
    const auto frequency = SDL_GetPerformanceFrequency();
    const auto started = steer ? audio_seconds() : 0.0;
    if (steer) begin_audio_frame(started);
    const auto period = steer
        ? host_simulation::Clock::steered_period(frequency, source.pal, queued_ms())
        : host_simulation::Clock::period(frequency, source.pal);
    const auto target = g_simulation_clock.deadline(SDL_GetPerformanceCounter(), period);
    source.post(target, frequency);
    {
        const ps2::hitch_history::Scope wait("clock-wait", "ee", source.source, target, frequency);
        wait_for_edge(target, frequency);
    }
    if (!steer) return;

    const double hold = audio_seconds();
    {
        const ps2::hitch_history::Scope wait("audio-ceiling", "ee", source.source, 0, 0,
                                            std::chrono::milliseconds(1));
        while (audio_active() && queued_ms() > host_simulation::Clock::audio_ceiling_ms &&
               audio_seconds() - hold < host_simulation::Clock::audio_timeout_seconds) SDL_Delay(1);
    }
    const double finished = audio_seconds();
    finish_audio_frame(started, finished);
    if (g_simulation_clock.audio_wait_finished(finished - hold))
        std::fprintf(stderr, "[audio] the device did not drain its queue for a second; using the nominal game clock until it recovers\n");
}
} // namespace host_window
