// Each window adapter defines its WindowDisplay before including this owner.
// Only the renderer knows how to submit, service and drain its source queue.
int run_window(const std::function<int()> &emulate, const std::function<int()> &finish_startup) {
    using namespace host_window;
    WindowDisplay display;
    const auto options = display.options();
    const auto fail_startup = [&](int status) {
        g_frame_log.finish();
        display.release();
        finish_audio();
        SDL_Quit();
        return status;
    };
    if (!g_frame_log.start(ps2::os::env("PS2_FRAME_LOG"), options.defer_log, options.interpreted))
        return fail_startup(1);
    g_waits.start();
    const auto snapshot = ps2::os::env("PS2_NATIVE_SNAPSHOT");
    if (!display.attach()) return fail_startup(1);
    // Finish overlapping reads after surface creation, before starting the
    // renderer or running any guest instructions.
    if (finish_startup) {
        if (const int error = finish_startup()) return fail_startup(error);
    }
    std::fprintf(stderr, "[window] presenting through the native Vulkan renderer\n");
    const auto direct = options.present_inline;
    ps2::g_options.on_vblank = [direct] {
        if (direct) poll();
        WindowFrame frame;
        if (direct) frame.post(direct);
        else WindowDisplay::post(frame);
        frame.report();
    };

    WindowPasses passes;
    if (!direct) display.start(!snapshot.empty());
    report_presentation_settings(g_window, display.limit(), options.history_ticks);

    int result = 0;
    if (direct) {
        result = emulate();
    } else {
        start_graphics_owner(options.enter_render, [&](std::uint32_t ticket) { passes.render(ticket, display, options); });
        result = run_sdl_loop(emulate, !snapshot.empty(), WindowDisplay::publish_tail,
                              [&] { return passes.service_input(options); });
    }

    finish_display(direct ? FinalOwner::synchronous : WindowDisplay::final_owner, g_graphics,
                   [&] { display.drain(); },
                   [&] { return write_native_snapshot(snapshot, WindowDisplay::read_frame, WindowDisplay::snapshot_source); },
                   result);
    if (options.stop_output) options.stop_output();
    const bool saved = finish_save_files(g_window, display.save_text());
    if (!saved) result = 2;
    finish_audio();
    if (options.after_audio) options.after_audio(result);
    report_presentation_statistics();
    display.release();
    if (!key_card_open()) SDL_Quit(); // A detached key-card dialog can still be inside SDL.
    passes.report();
    display.report();

    if (direct && saved) {
        g_frame_log.finish();
        return result;
    }
    // Threaded players bypass atexit. A discarded save must not be retried
    // there, and a timed-out writer may still refer to process-owned state.
    if (ps2::g_options.on_exit) ps2::g_options.on_exit();
    g_frame_log.finish();
    std::fflush(nullptr);
    if (options.complete) options.complete(result);
    std::_Exit(result);
}
