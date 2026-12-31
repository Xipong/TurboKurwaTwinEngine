// Included inside ps2::quick after the game has supplied its checkpoint policy.
void write_report(const std::shared_ptr<ReportShot> &shot, bool emergency,
                  std::vector<std::uint8_t> state, const std::string &state_error,
                  const char *description, const char *label, const std::string &source) {
    const bool has_state = !state.empty();
    const auto report_frame = frames_run();
    // Two reports can share a frame and a wall-clock second. Reserve a
    // fresh directory so an old state never accompanies a refused report.
    const auto name = os::local_file_stamp() + "_" + frame_text(report_frame) + (emergency ? "_noanswer" : "");
    const auto root = reports_dir();
    std::error_code error;
    fs::create_directories(root, error);
    fs::path dir = root / name;
    for (unsigned n = 2; !error && !fs::create_directory(dir, error); ++n) {
        if (n > 100) {
            report_notice(4, "Could not reserve a new report folder");
            return;
        }
        dir = root / (name + "_" + std::to_string(n));
    }
    if (error) {
        report_notice(4, "Could not write the report: no folder " + os::utf8(dir));
        return;
    }
    std::vector<std::uint8_t> card;
    const bool has_card = memory_card_image(card, !emergency);
    std::vector<std::uint32_t> pixels;
    std::uint32_t w = 0, h = 0;
    const bool has_picture = take_picture(shot, pixels, w, h, emergency) && valid_frame_size(pixels, w, h);
    // the pad recording since the last quick save or load (or the start of the run), and the state it began from: with those the
    // report can be replayed (docs/replay.md)
    std::string inputs;
    fs::path inputs_state, inputs_card;
    CardAt card_at = CardAt::none;
    std::string inputs_error;
    if (!emergency && rec_flush()) {
        if (read_whole(g_rec.path, inputs, 32)) {
            inputs += "e " + std::to_string(g_rec.last_frame) + "\n";
            inputs_state = g_rec.state;
            card_at = g_rec.card;
            if (card_at == CardAt::own) inputs_card = with_suffix(g_rec.path, ".ps2");
        } else {
            inputs.clear();
            inputs_error = "cannot read recording " + os::utf8(g_rec.path);
        }
    } else if (!emergency) {
        inputs_error = g_rec.error;
    }
    std::string log = g_options.recent_log ? g_options.recent_log(kReportLines) : std::string("(the log was not captured in this run)\n");
    std::string info = report_info(g_report_frames, g_options, label, source,
                                   report_frame, emergency, dir, has_card, has_picture,
                                   {state.size(), description, state_error});
    if (!worker().post([dir, state = std::move(state), card = std::move(card), pixels = std::move(pixels), w, h,
                        log = std::move(log), info = std::move(info), has_state, has_card, has_picture,
                        inputs = std::move(inputs), inputs_state, inputs_card, card_at, inputs_error]() mutable {
        std::string why;
        // Keep the small manifest even if a large payload fills the disk.
        bool ok = write_whole(dir / "info.txt", info.data(), info.size(), why);
        ok = write_whole(dir / "log.txt", log.data(), log.size(), why) && ok;
        if (has_picture) {
            const std::vector<std::uint8_t> png = make_png(pixels.data(), w, h);
            ok = write_whole(dir / "picture.png", png.data(), png.size(), why) && ok;
        }
        if (has_card) ok = write_whole(dir / "report.state.ps2", card.data(), card.size(), why) && ok;
        if (has_state) ok = write_whole(dir / "report.state", state.data(), state.size(), why) && ok;
        if (!inputs.empty()) {
            // The recording, not current file availability, determines its origin.
            // Copy after earlier queued saves and retain the other diagnostics on failure.
            const auto copy = [&](const fs::path &from, const std::string &name, bool required = true) {
                std::error_code error;
                if (fs::copy_file(from, dir / name, error)) return;
                if (!required && error == std::errc::no_such_file_or_directory) return;
                if (inputs_error.empty()) inputs_error = "cannot copy " + name + ": " + error.message();
            };
            const bool with_state = !inputs_state.empty();
            if (with_state) {
                copy(inputs_state, "recording.state");
                // Preserve the original state companion when present. Only
                // a recording declaring `card state` depends on that copy.
                copy(with_suffix(inputs_state, ".ps2"), "recording.state.ps2", card_at == CardAt::state);
            }
            const std::string recording_name = with_state ? "recording.state.inputs" : "recording.inputs";
            ok = write_whole(dir / recording_name, inputs.data(), inputs.size(), why) && ok;
            if (card_at == CardAt::own) copy(inputs_card, recording_name + ".ps2");
        }
        if (!inputs_error.empty()) {
            info += "\nInput recording: " + inputs_error + "\n";
            std::string ignored;
            write_whole(dir / "info.txt", info.data(), info.size(), ignored);
            if (ok) why = inputs_error;
            ok = false;
        }
        std::fprintf(stderr, "[keys] report written: %s%s\n", os::utf8(dir).c_str(), ok ? "" : (" (a file failed: " + why + ")").c_str());
        report_notice(ok ? 3 : 4, ok ? "Problem noted (F9), thank you" : "The report could not be written completely: " + why);
    })) report_notice(4,"File writer busy; retry F9");
}
