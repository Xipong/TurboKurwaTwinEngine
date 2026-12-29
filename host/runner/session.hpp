#pragma once

#include "runner/diagnostics.hpp"
#include "ps2/audio_clock.hpp"
#include <functional>
#ifdef PS2_PROFILE
#include "profile.hpp"
#endif

namespace host_runner {

// Installed media, optional content and title-specific bindings must already
// be validated. Their owners live on the calling EE stack until run returns.
struct Session {
    bool trace_audio = false;
    int (*execute)() = ps2::run;
    void (*before_replay)() = nullptr;
    void (*prepare_labels)(bool window) = nullptr;
    std::function<void(int)> completed;
    void (*aborted)() = nullptr;
    int (*run_script)(const std::string &, const std::function<int()> &) = nullptr;
#ifdef PS2_PROFILE
    bool (*start_trace)() = nullptr;
    void (*write_trace)() = nullptr;
#endif

    int run(Launch &launch, std::uint32_t entry) const {
        const bool window = launch.window;
        auto &load_path = launch.load_path;
        const bool report_audio_clock = ps2::os::env("PS2_AUDIO_CLOCK") == "1";
        ps2::audio_clock::configure(trace_audio || report_audio_clock);
        ps2::boot(entry, launch.args);
        if (load_path == "newest") {  // the newest quick save (F5) of this game
            load_path = ps2::quick_newest_state();
            if (load_path.empty()) std::fprintf(stderr, "[state] there is no quick save yet: starting from the beginning\n");
        }
        if (!load_path.empty() && !ps2::load_state(load_path)) return 1;
        ps2::g_options.load_state_path = load_path;
        // A window run records the pad (docs/replay.md) unless PS2_RECORD=0 or --no-record; a replay never records.
        const bool replaying = !ps2::g_options.replay_path.empty();
        ps2::g_options.auto_record = window && !launch.no_record && !replaying && ps2::os::env("PS2_RECORD") != "0";
        if (replaying) {
            if (before_replay) before_replay();
            if (!ps2::replay_begin()) return 5;
        } else {
            ps2::record_begin_run();
        }
        if (prepare_labels) prepare_labels(window);
        const auto script = run_script && !window && !replaying ? ps2::os::env("PS2_PAD_SCRIPT") : std::string{};
        if (!script.empty() && (!ps2::g_options.presses.empty() || !ps2::g_options.axis_presses.empty())) {
            std::fputs("[pad] use either PS2_PAD_SCRIPT or direct guest presses, not both\n", stderr);
            return 2;
        }
        const auto run_session = [&]() -> int {
            try {
                const int status = execute();
                if (completed) completed(status);
                return status;
            } catch (const std::exception &error) {
                std::fprintf(stderr, "[ee] session aborted: %s\n", error.what());
                if (aborted) aborted();
                return 2;
            }
        };
#ifdef PS2_PROFILE
        const char *profile = std::getenv("PS2_PROFILE");
        const char *profile_from = std::getenv("PS2_PROFILE_FROM");
        // Never suspend the EE from two independent profilers.
        const bool tracing = start_trace && start_trace();
        if (tracing) profile = nullptr;
        if (profile) start_profile(profile_from ? std::strtoull(profile_from, nullptr, 10) : 0);
#endif
        const int result = script.empty() ? run_session() : run_script(script, run_session);
#ifdef PS2_PROFILE
        if (tracing) write_trace();
        if (profile) write_profile(profile);
#endif
        if (report_audio_clock) ps2::audio_clock::report();
        // Windowed runs retry the final card on the SDL thread.
        if (!window && !ps2::flush_memory_card()) return 2;
        if (ps2::quick_file_shutdown_failed()) return 2;
        if (!result && ps2::replay_active()) return ps2::replay_status();
        return result;
    }
};

// A timed-out save worker may still refer to process-owned state. Flush
// diagnostics before terminating without invoking static destructors.
[[noreturn]] inline void exit_process(int result) {
    if (ps2::g_options.on_exit) ps2::g_options.on_exit();
    std::fflush(nullptr);
    std::_Exit(result);
}

inline int run_inline(const std::function<int()> &emulate, void (*shutdown)()) {
    const int result = emulate();
    if (ps2::quick_file_shutdown_failed()) exit_process(2);
    shutdown();
    return result;
}

// The queue owner drains capture work after EE completion. A profiler can
// stop at its final requested marker without consuming newer source frames.
struct Headless {
    std::function<void()> start_workers;
    std::function<void()> publish;
    std::function<void()> before_present;
    bool (*profile_pending)() = nullptr;
    void (*wait_for_progress)(ps2::Rendered, std::uint32_t) = nullptr;
    std::function<int(int)> shutdown;
};

inline int run_headless(const std::function<int()> &emulate, const Headless &render) {
    log_machine();
    ps2::init_graphics();
    ps2::g_options.on_vblank = [] { ps2::post_present(); };
    ps2::start_render_thread();
    if (render.start_workers) render.start_workers();
    std::atomic<bool> done{false};
    int result = 0;
    ps2::host::BigStackThread emulation([&] {
        result = emulate();
        render.publish();
        done.store(true);
        ps2::wake_render_thread();
    });
    for (;;) {
        const auto ticket = ps2::render_wake_ticket();
        const bool finished = done.load();
        const bool finishing_profile = finished && render.profile_pending;
        if (finishing_profile && !render.profile_pending()) break;
        // A zero budget consumes one ordered unit and returns before later work.
        const auto state = ps2::render_pending(false, render.before_present, finishing_profile ? 0.0 : 8.0);
        if (state == ps2::Rendered::idle) {
            if (finished) break;
            ps2::wait_render_work(4, ticket);
        } else if (render.wait_for_progress) {
            render.wait_for_progress(state, ticket);
        }
    }
    emulation.join();
    exit_process(render.shutdown(result));
}

}  // namespace host_runner
