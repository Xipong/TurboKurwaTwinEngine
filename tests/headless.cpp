#include "runner/session.hpp"
#include <latch>

namespace {
std::latch live{1}, finished{1};
bool capture, published;
unsigned turns, waits;
double live_budget;

void check(bool ok, const char *why) {
    if (!ok) {
        std::fprintf(stderr, "%s\n", why);
        std::exit(1);
    }
}
}

namespace ps2 {
Options g_options;
void init_graphics() {}
void start_render_thread() {}
void post_present() {}
bool frame_dump_failed() noexcept { return false; }
std::uint32_t render_wake_ticket() { return turns; }
void wait_render_work(int, std::uint32_t) { check(false, "unexpected idle wait"); }
void wake_render_thread() { finished.count_down(); }

Rendered render_pending(bool surface, double budget_ms) {
    check(!surface, "unexpected surface");
    if (!turns++) {
        // Make the EE finish during the first live slice. The next turn
        // must see the final publication, independent of OS scheduling.
        live_budget = budget_ms;
        live.count_down();
        finished.wait();
        return Rendered::presented;
    }
    check(published, "render before final publication");
    check(budget_ms > 0 && budget_ms == live_budget, "drain changed the source work budget");
    if (turns == 2) return Rendered::waiting_gpu;
    if (turns == 3) return Rendered::busy; // completed profile marker
    check(capture, "consumed work past the final marker");
    return Rendered::idle;
}
}

int main(int argc, char **) {
    capture = argc > 1;
    host_runner::Headless render;
    render.publish = [] { published = true; };
    if (!capture) render.profile_pending = [] { return turns < 3; };
    render.wait_for_progress = [](ps2::Rendered state, std::uint32_t ticket) {
        if (!ps2::render_waiting(state)) return;
        check(ticket == 1 && state == ps2::Rendered::waiting_gpu, "lost GPU wake ticket");
        ++waits;
    };
    render.shutdown = [] {
        check(turns == (capture ? 4u : 3u) && waits == 1, "incomplete drain");
    };
    return host_runner::run_headless([] { live.wait(); return 0; }, render);
}