// Compiled once by the adapter that owns the render callbacks.
#include "window/player.hpp"
#include "window/sdl_session.hpp"
#include "window/final_frame.hpp"
#include "window/controls.hpp"
#include "window/audio.hpp"
#include "window/diagnostics.hpp"
#include "window/save_shutdown.hpp"
#include "big_stack_thread.hpp"
#include "native_snapshot.hpp"
#include "presentation.hpp"
#include "ps2/os.hpp"
#include "ps2/at1_tail_trace.hpp"
#include <memory>
#include "ps2/system.hpp"
#include <SDL_syswm.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <utility>

namespace host_window {

host_presentation::GraphicsThread g_graphics;

static bool attach_gpu() {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(g_window, &info)) {
        std::fprintf(stderr, "[window] Vulkan attach refused: SDL WMInfo: %s\n", SDL_GetError());
        return false;
    }
    ps2::WindowTarget target;
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(g_window, &w, &h);
    target.width = static_cast<std::uint32_t>(w);
    target.height = static_cast<std::uint32_t>(h);
    switch (info.subsystem) {
#if defined(SDL_VIDEO_DRIVER_X11)
    case SDL_SYSWM_X11:
        target.kind = ps2::WindowTarget::X11;
        target.display = info.info.x11.display;
        target.window = static_cast<std::uint64_t>(info.info.x11.window);
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_WAYLAND)
    case SDL_SYSWM_WAYLAND:
        target.kind = ps2::WindowTarget::Wayland;
        target.display = info.info.wl.display;
        target.surface = info.info.wl.surface;
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_WINDOWS)
    case SDL_SYSWM_WINDOWS:
        target.kind = ps2::WindowTarget::Win32;
        target.display = info.info.win.hinstance;
        target.surface = info.info.win.window;
        break;
#endif
    default:
        std::fprintf(stderr, "[window] Vulkan attach refused: unsupported SDL subsystem=%d\n", int(info.subsystem));
        return false;
    }
    // attach_window selects the native Vulkan adapter against this surface.
    const bool attached = ps2::attach_window(target);
    if (!attached) std::fprintf(stderr, "[window] Vulkan attach refused downstream: kind=%d drawable=%dx%d\n", int(target.kind), w, h);
    return attached;
}

void window_pixels(int &w, int &h) {
    w = h = 0;
    SDL_GetWindowSizeInPixels(g_window, &w, &h);
}

// Read pixels on the last display owner, before releasing the surface.
static bool write_native_snapshot(const std::string &target, const auto &capture, const char *source) {
    if (target.empty()) return true;
    std::uint32_t width = 0, height = 0;
    std::string error;
    bool ok = false;
    try {
        ok = native_snapshot::capture(target, capture, error, width, height);
    } catch (const std::exception &e) { error = e.what(); }
    if (ok) std::fprintf(stderr, "[native-snapshot] wrote P6 %ux%u from %s: %s\n", width, height, source, target.c_str());
    else std::fprintf(stderr, "[native-snapshot] ERROR: %s; target=%s\n", error.c_str(), target.c_str());
    return ok;
}

// EE cadence and display admission are independent. Establish the source
// mapping before posting, then let diagnostics observe the completed edge.
struct WindowFrame {
    static std::uint64_t begin() {
        host_presentation::boundary.ee_vblank();
        return ps2::frames_run();
    }
    const std::uint64_t source = begin();
    FrameTiming timing;

    void post(void (*publish)(), bool trace = false, decltype(&wait_until) wait = wait_until) {
        const TimedSourcePost event{source, ps2::g_options.pal, publish, trace || timing.logging, timing.begin, timing.end};
        pace(event, wait);
        if (timing.logging) timing.paced();
    }
    void report() const { if (timing.logging) timing.report(source); }
};

static void start_graphics_owner(void (*initialize)(), auto render) {
    start_window_watchdog();
    g_graphics.start(ps2::wake_render_thread, [initialize] {
        ps2::host::reserve_crash_stack();
        if (initialize) initialize();
    }, ps2::render_wake_ticket, std::move(render));
}

struct PollSample {
    std::uint64_t frame{};
    std::uint32_t wake{};
};

static void poll_window(PollSample sample) {
    const ps2::hitch_history::Scope activity("window-poll", "window", sample.frame, sample.wake, 0,
                                            std::chrono::milliseconds(1));
    if (!ps2::hitch::on()) return poll();
    const auto begin = WaitLog::Clock::now();
    poll();
    const double ms = WaitLog::ms(begin);
    if (ms > ps2::hitch::threshold_ms() / 3)
        std::fprintf(stderr, "[hitch] window event polling took %.1f ms (around frame %llu)\n",
                     ms, static_cast<unsigned long long>(ps2::frames_run()));
}

// The SDL owner drains input while the EE and graphics owners progress.
// Only the adapter knows which final render work the EE still has to publish.
static int run_sdl_loop(const std::function<int()> &emulate, bool want_native_snapshot,
                        void (*publish_tail)(), auto service_input) {
    std::atomic<bool> done{false};
    int result = 0;
    ps2::host::BigStackThread emulation([&] {
        result = emulate();
        if (want_native_snapshot) ps2::post_present();
        publish_tail();
        done.store(true, std::memory_order_release);
        ps2::wake_render_thread();
    });
    while (!done.load(std::memory_order_acquire)) try {
        const PollSample sample = service_input();
        if (done.load(std::memory_order_acquire)) break;
        // Leave the first event in the queue. The regular poll owns all
        // delivery and maintains the same 4 ms input cadence on timeout.
        window_stage("waiting for SDL events");
        const ps2::hitch_history::Scope wait("sdl-event-wait", "window", sample.frame, 4, 0,
                                            std::chrono::milliseconds(8));
        SDL_WaitEventTimeout(nullptr, 4);
    } catch (...) {
        std::terminate();
    }
    emulation.join();
    return result;
}

// Adapter-owned device and diagnostic hooks. Only synchronous presenters
// can publish directly on the SDL owner instead of starting queue consumers.
struct PresentationOptions {
    bool defer_log{};
    FrameLog::Counter interpreted{};
    int history_ticks{};
    void (*present_inline)(){};
    void (*enter_render)(){};
    void (*before_poll)(){};
    void (*wait_for_render)(std::uint32_t, bool, bool){};
    void (*stop_output)(){};
    void (*after_audio)(int){};
    void (*complete)(int){};
};

// Separate the time spent admitting the previous picture from the work
// on the next one. A blocked source can be retained without submission.
struct RenderTurn {
    const std::uint32_t ticket;
    const std::uint32_t prior;
    ps2::tail_trace::WindowPresentTrace *decisions;
    const bool tracing;
    bool held = false;
    WaitLog::Clock::time_point begin{};

    void begin_work(bool hold = false) {
        held = hold;
        if (tracing) begin = WaitLog::Clock::now();
    }

    ps2::Rendered submit(auto work) const {
        const ps2::hitch_history::Scope scope("render-turn", "graphics", prior, ticket, 0,
                                              std::chrono::milliseconds(1));
        return work();
    }
};

// Graphics and SDL never write the same trace. One marker is published to
// identify the visible source while the SDL owner is serving an input event.
class WindowPasses {
    using Clock = WaitLog::Clock;
    using Trace = ps2::tail_trace::WindowPresentTrace;
    const bool slow = ps2::os::env("AT1_HOST_PRESENT_TAIL") == "1";
    const bool tracing = slow || ps2::tail_trace::range().first;
    const bool markers = tracing || ps2::hitch_history::enabled();
    std::unique_ptr<Trace> graphics, input;
    std::atomic<std::uint32_t> observed{};

public:
    WindowPasses() {
        if (tracing) {
            graphics = std::make_unique<Trace>();
            input = std::make_unique<Trace>();
        }
    }

    void render(std::uint32_t ticket, auto &display, const PresentationOptions &options) {
        using namespace std::chrono_literals;
        const auto prior = markers ? ps2::picture_frame() : 0;
        const bool trace_prior = tracing && ps2::tail_trace::includes(prior);
        const auto start = g_waits.mark();
        RenderTurn turn{ticket, prior, slow || trace_prior ? graphics.get() : nullptr, tracing};
        const auto state = display.render(turn);
        const bool idle = state == ps2::Rendered::idle || ps2::render_waiting(state);
        const auto marker = markers ? ps2::picture_frame() : 0;
        const bool trace_marker = tracing && ps2::tail_trace::includes(marker);
        if (slow || trace_marker) {
            const auto now = Clock::now();
            if ((trace_marker && state == ps2::Rendered::presented) ||
                now - turn.begin >= (trace_marker ? 1ms : 6ms))
                graphics->record("window-render", marker, prior, static_cast<unsigned>(state), turn.begin, now);
        }
        const auto end = g_waits.mark();
        if (idle) {
            const ps2::hitch_history::Scope wait("window-wait", "graphics", marker, ticket, 0, 1ms);
            const auto begin = slow || trace_marker ? Clock::now() : Clock::time_point{};
            if (options.wait_for_render)
                options.wait_for_render(ticket, turn.held || ps2::render_waiting(state), state == ps2::Rendered::waiting_gpu);
            else ps2::wait_render_work(4, ticket);
            if (begin != Clock::time_point{}) {
                const auto now = Clock::now();
                const auto wake = ps2::render_wake_ticket();
                if (now - begin >= (trace_marker ? 1ms : 8ms) || (trace_marker && wake != ticket))
                    graphics->record("window-wait", marker, ticket, wake, begin, now);
            }
        }
        if (g_waits.on) g_waits.graphics_pass(start, end, idle);
        if (markers) observed.store(marker, std::memory_order_relaxed);
    }

    PollSample service_input(const PresentationOptions &options) {
        using namespace std::chrono_literals;
        const auto prior = observed.load(std::memory_order_relaxed);
        const bool trace_prior = tracing && ps2::tail_trace::includes(prior);
        const PollSample sample{prior, markers ? ps2::render_wake_ticket() : 0};
        const auto begin = slow || trace_prior ? Clock::now() : Clock::time_point{};
        if (options.before_poll) options.before_poll();
        poll_window(sample);
        if (begin != Clock::time_point{}) {
            const auto end = Clock::now();
            if (end - begin >= (trace_prior ? 1ms : 3ms))
                input->record("window-poll", prior, sample.wake, ps2::render_wake_ticket(), begin, end);
        }
        return sample;
    }

    void report() const {
        ps2::tail_trace::finish_events(stderr);
        if (graphics) graphics->finish(stderr);
        if (input) input->finish(stderr);
    }
};

} // namespace host_window
