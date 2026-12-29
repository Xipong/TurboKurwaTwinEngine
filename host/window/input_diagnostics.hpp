#pragma once

#include "window/diagnostics.hpp"

#include <SDL.h>
#include <cstdio>

namespace host_window {
inline bool timed_poll_event(SDL_Event &e) {
    window_stage("asking the system for window events (SDL_PollEvent)");
    if (!ps2::hitch::on()) return SDL_PollEvent(&e) != 0;
    const auto t0 = ps2::hitch::Clock::now();
    const bool got = SDL_PollEvent(&e) != 0;
    const double ms = ps2::hitch::ms_since(t0);
    if (ms > ps2::hitch::threshold_ms() / 3)
        std::fprintf(stderr, "[hitch] SDL_PollEvent took %.1f ms (it returned %s, event type 0x%x)\n", ms, got ? "an event" : "nothing", got ? e.type : 0u);
    return got;
}

struct EventTimer {
    Uint32 type;
    ps2::hitch::Clock::time_point t0 = ps2::hitch::on() ? ps2::hitch::Clock::now() : ps2::hitch::Clock::time_point{};
    ~EventTimer() {
        if (!ps2::hitch::on()) return;
        const double ms = ps2::hitch::ms_since(t0);
        if (ms > ps2::hitch::threshold_ms() / 3) std::fprintf(stderr, "[hitch] handling the event of type 0x%x took %.1f ms\n", type, ms);
    }
};

struct ControllerTimer {
    ps2::hitch::Clock::time_point t0{};
    ControllerTimer() {
        window_stage("reading the controllers");
        if (ps2::hitch::on()) t0 = ps2::hitch::Clock::now();
    }
    ~ControllerTimer() {
        if (!ps2::hitch::on()) return;
        const double ms = ps2::hitch::ms_since(t0);
        if (ms > ps2::hitch::threshold_ms() / 3)
            std::fprintf(stderr, "[hitch] reading the controllers and the notice took %.1f ms\n", ms);
    }
};
} // namespace host_window
