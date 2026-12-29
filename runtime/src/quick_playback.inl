bool replay_active() { return quick::g_rep.active; }
int replay_status() { return quick::g_rep.status; }
void record_begin_run(std::string_view boot_mode) { quick::record_run_start(boot_mode); }

bool replay_begin(bool (*restore_boot_mode)(std::string_view)) {
    std::ifstream f(os::path(g_options.replay_path), std::ios::binary);
    if (!f) {
        std::fprintf(stderr, "[replay] cannot open %s\n", g_options.replay_path.c_str());
        quick::g_rep.status = 5;
        return false;
    }
    quick::Replay &r = quick::g_rep;
    if (!quick::read_playback(f, r)) {
        std::fprintf(stderr, "[replay] %s is not a recording of this program\n", g_options.replay_path.c_str());
        r.status = 5;
        return false;
    }
    if (!r.boot_mode.empty() && (!g_options.load_state_path.empty() || !restore_boot_mode || !restore_boot_mode(r.boot_mode))) {
        std::fprintf(stderr, "[replay] cannot apply recorded power-on mode %s\n", r.boot_mode.c_str());
        r.status = 5;
        return false;
    }
    if (!g_options.rtc_epoch) g_options.rtc_epoch = r.rtc;  // --rtc wins
    quick::observe_recording_reads([](bool) { return quick::g_rep.read_ready(); });
    r.active = true;
    std::fprintf(stderr, "[replay] %s: frames %llu to %llu, %zu checkpoints\n", g_options.replay_path.c_str(), static_cast<unsigned long long>(r.began),
                 static_cast<unsigned long long>(r.end), r.checks.size());
    return true;
}
