// The adapter binds its queue and exact selected picture. Reports and
// numbered dumps both read that picture on the graphics owner.
namespace {
std::atomic<bool> g_dump_failed{false};

void capture_picture(const quick::ReportPicture &picture) {
    const auto source = tail_trace::source_frame;
    {
        const tail_trace::Scope capture("render-seal-capture", source);
        quick::on_present(picture);
    }
    if (g_options.frames_dir.empty()) return;
    const auto frame = picture_frame();
    const auto &selected = g_options.frame_capture_frames;
    const bool requested = std::binary_search(selected.begin(), selected.end(), frame);
    if (!requested && (!g_options.frame_every || frame % g_options.frame_every)) return;
    const tail_trace::Scope capture("render-seal-copy", frame);
    std::vector<std::uint32_t> rgba;
    std::uint32_t w = 0, h = 0;
    if (!graphics::display(picture, rgba, w, h)) {
        // Periodic captures may span blank fields before display enable.
        if (requested) {
            std::fprintf(stderr, "[capture] no image at requested frame %llu\n", static_cast<unsigned long long>(frame));
            g_dump_failed.store(true, std::memory_order_relaxed);
        }
        return;
    }
    if (!write_frame_dump(g_options.frames_dir, frame, rgba, w, h))
        g_dump_failed.store(true, std::memory_order_relaxed);
}
} // namespace

bool frame_dump_failed() noexcept { return g_dump_failed.load(std::memory_order_relaxed); }

void enter_render_thread() {
    graphics::queue::role() = graphics::queue::Role::Render;
    tune_render_owner();
}

std::uint32_t render_wake_ticket() { return graphics::queue::render().wake_ticket(); }
void wait_render_work(int timeout_ms, std::uint32_t observed_wake) {
    graphics::queue::render().wait_for_work(timeout_ms, observed_wake);
}
void wake_render_thread() { graphics::queue::render().wake(); }
