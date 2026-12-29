// Included inside ps2::quick after the recording format and replay
// observation source. Only the emulation thread samples live pads and RAM.
// ReplayQueue serializes those samples and owns the output file.

const std::string kCheckHeader = "check-every " + std::to_string(kCheckEvery) + " slices " + std::to_string(kSlices);
constexpr int kFlushEvery = 60;        // frames between requested flushes; a stalled writer can increase the crash-loss window
constexpr std::size_t kKeepRuns = 10;  // run_*.inputs files kept

struct Recorder {
    std::unique_ptr<AsyncReplayRecord> sink;
    fs::path path;
    fs::path state;  // the quick save it began from, empty for the power-on
    PadSample last[2];
    bool first = true;
    std::string pad_lines;
    std::string error;
    int unflushed = 0;
    std::uint64_t last_frame = 0;  // the newest frame in the file (a quick load changes g_frames before the recording ends)
    std::uint64_t read_poll{}, first_miss{};

    // Store consecutive cold polls as a range, even if a read spans many
    // scheduler slices. Split at frame boundaries for partial recordings.
    void flush_misses() {
        if (!first_miss) return;
        pad_lines += "io-wait " + std::to_string(first_miss) + " " + std::to_string(read_poll) + "\n";
        first_miss = 0;
    }
    bool observe_read(bool ready) {
        if (ready) flush_misses();
        else if (!first_miss) first_miss = read_poll + 1;
        ++read_poll;
        return ready;
    }
};
Recorder g_rec;
// Any failed recording in this session must reach the process exit status,
// including one rotated away by a later quick save or load.
bool g_record_failed = false;

void recording_error(const char *operation, std::error_code error) {
    g_record_failed = true;
    g_rec.error = std::string("cannot ") + operation + " recording " + os::utf8(g_rec.path) + ": " +
                  error.message();
    std::fprintf(stderr, "[replay] %s\n", g_rec.error.c_str());
}

void recording_error(const char *operation, int code) {
    recording_error(operation, std::error_code(code ? code : EIO, std::generic_category()));
}

bool recording_active() {
    if (!g_rec.sink) return false;
    if (const auto failure = g_rec.sink->failure(); failure && g_rec.error.empty())
        recording_error(failure->operation, failure->code);
    return g_rec.error.empty();
}

void close_recording() {
    if (g_rec.sink) {
        g_rec.sink->close();
        (void)recording_active();
        g_rec.sink.reset();
    }
    observe_recording_reads(nullptr);
    g_rec.read_poll = g_rec.first_miss = 0;
    g_rec.pad_lines.clear();
    g_rec.unflushed = 0;
}

// Reports and finalization must resolve every deferred checkpoint. Routine
// flushes travel with the frame packet and can leave work outstanding.
bool rec_flush(bool final = true, std::string trailer = {}) {
    if (!recording_active()) return false;
    try {
        if (!g_rec.sink->flush(std::move(trailer), final ? ReplayDrain::required : ReplayDrain::available)) {
            (void)recording_active();
            return false;
        }
    } catch (const std::bad_alloc &) {
        recording_error("flush checkpoints for", ENOMEM);
        return false;
    } catch (const std::system_error &error) {
        recording_error("flush checkpoints for", error.code());
        return false;
    }
    g_rec.unflushed = 0;
    return recording_active();
}

void record_stop() {
    if (!g_rec.sink) return;
    if (recording_active()) {
        try {
            g_rec.flush_misses();
            g_rec.pad_lines += "e " + std::to_string(g_rec.last_frame) + "\n";
            (void)rec_flush(true, std::move(g_rec.pad_lines));
        } catch (const std::bad_alloc &) {
            recording_error("finish", ENOMEM);
        }
    }
    close_recording();
}

// A save owns a card image. Power-on and quick load need their own copy
// because loading a state leaves the current card in place.
enum class CardAt { own, state };

void record_start(const fs::path &file, const fs::path &state, CardAt card_at) {
    record_stop();
    std::error_code error;
    fs::create_directories(file.parent_path(), error);
    g_rec.path = file;
    g_rec.error.clear();
    auto *opened = os::open(os::utf8(file), "wb");
    if (!opened) {
        recording_error("open", errno);
        return;
    }
    try {
        std::fpos_t start{};
        g_rec.sink = std::make_unique<AsyncReplayRecord>(opened, std::fgetpos(opened, &start) == 0);
    } catch (const std::system_error &error) {
        std::fclose(opened);
        recording_error("start writer for", error.code());
        return;
    } catch (...) {
        std::fclose(opened);
        recording_error("start writer for", ENOMEM);
        return;
    }
    g_rec.state = state;
    g_rec.first = true;
    g_rec.last_frame = g_frames;
    std::string header = "ps2-inputs " + std::to_string(kRecordingVersion) + "\n" + kCheckHeader + "\n";
    header += std::string("pal ") + (g_options.pal ? "1" : "0") + "\n";
    append_recording_source(header);
    if (state.empty()) header += "start power-on frame 0\n";
    else header += "start state " + os::utf8(state.filename()) + " frame " + std::to_string(g_frames) + "\n";
    header += "recorded " + os::local_file_stamp() + "\n";
    if (g_options.rtc_epoch) header += "rtc " + std::to_string(g_options.rtc_epoch) + "\n";
    if constexpr (kRecordingVersion == 2) header += "pace 1\n";
    const char *card_line = "card none\n";
    if (!g_options.memcard_path.empty()) {
        if (card_at == CardAt::state) {
            card_line = "card state\n";
        } else {
            std::vector<std::uint8_t> card;
            if (memory_card_image(card, true)) {
                if (worker().post([copy = with_suffix(file, ".ps2"), card = std::move(card)]() {
                    std::string why;
                    if (!write_whole(copy, card.data(), card.size(), why)) std::fprintf(stderr, "[replay] the card copy of the recording was not written: %s\n", why.c_str());
                })) card_line = "card file\n";
                else std::fprintf(stderr,"[replay] file writer busy; recording has no card copy\n");
            }
        }
    }
    header += card_line;
    if (!rec_flush(false, std::move(header))) {
        close_recording();
        return;
    }
    observe_recording_reads([](bool ready) { return !g_rec.error.empty() ? ready : g_rec.observe_read(ready); });
    std::fprintf(stderr, "[replay] recording the pad from frame %llu into %s\n", static_cast<unsigned long long>(g_frames), os::utf8(file).c_str());
}

// ---- the replay ----

struct Replay {
    DigestSequence digests;
    unsigned slices = kSlices;

    std::uint64_t sample(std::uint64_t frame, bool compare) {
        constexpr auto discard = [](std::uint64_t, std::uint64_t) {};
        digests.sample(frame, discard, slices);
        if (compare) digests.drain(true, discard);
        return digests.chain();
    }
    bool active = false;
    bool first = true;
    bool finished = false;
    int status = 4;  // see replay_status()
    std::uint64_t began = 0;
    std::uint64_t end = 0;
    std::uint64_t checked = 0;
    std::uint64_t last_good = 0;
    std::uint64_t first_bad = 0;  // --replay-continue: the checkpoint where the game first went another way, 0 until then
    std::map<std::uint64_t, std::vector<std::pair<int, PadSample>>> pads;
    std::map<std::uint64_t, std::uint32_t> checks;
    std::uint64_t read_poll{};
    std::deque<std::pair<std::uint64_t, std::uint64_t>> misses;
    bool read_ready() {
        ++read_poll;
        if (misses.empty() || read_poll < misses.front().first) return true;
        if (read_poll == misses.front().second) misses.pop_front();
        return false;
    }
};
Replay g_rep;

void replay_error(int status, const std::string &why) {
    g_rep.status = status;
    g_rep.finished = true;
    halt(why);
}

void append_pad_line(int port, const auto &s) {
    char line[96];
    std::snprintf(line, sizeof line, "p%d %llu %04X %u %u %u %u %u %u %d", port,
                  static_cast<unsigned long long>(g_frames), s.buttons, s.axes[0], s.axes[1],
                  s.axes[2], s.axes[3], s.l2, s.r2, s.connected ? 1 : 0);
    g_rec.pad_lines += line;
    if constexpr (kRecordingVersion == 2) {
        std::snprintf(line, sizeof line, " %u %u", unsigned(s.cross), unsigned(s.square));
        g_rec.pad_lines += line;
    }
    g_rec.pad_lines += '\n';
}

// the pad states of this frame (system.cpp, latch_pads)
void pads_hook(PadSample (&pads)[2], unsigned &apply) {
    if (g_rep.active) {
        if (g_rep.finished) return;
        if (g_rep.first) {
            g_rep.first = false;
            if (g_rep.began + 1 != g_frames) {
                std::fprintf(stderr, "[replay] the recording began at frame %llu, but this run is at frame %llu: wrong state for this recording?\n",
                             static_cast<unsigned long long>(g_rep.began), static_cast<unsigned long long>(g_frames - 1));
                replay_error(5, "wrong start for the recording");
                return;
            }
        }
        apply = 0;
        const auto it = g_rep.pads.find(g_frames);
        if (it != g_rep.pads.end())
            for (const auto &entry : it->second) {
                pads[entry.first] = entry.second;
                apply |= 1u << entry.first;
            }
        return;
    }
    if (!recording_active()) return;
    if (g_rec.first) apply = 3;  // the first frame gives the game the whole state, whatever the state it was loaded from held
    for (int p = 0; p < 2; ++p) {
        if (!g_rec.first && pads[p] == g_rec.last[p]) continue;
        g_rec.last[p] = pads[p];
        append_pad_line(p + 1, pads[p]);
    }
    g_rec.first = false;
}

void frame_check() {
    if (g_rep.active) {
        if (g_rep.finished) return;
        // A stream can have sparse checks or end with unverified pads.
        // Chain every frame up to the final requested comparison.
        if (!g_rep.first_bad && !g_rep.checks.empty() && g_frames <= g_rep.checks.rbegin()->first) {
            const auto it = g_rep.checks.find(g_frames);
            const auto chain = g_rep.sample(g_frames, it != g_rep.checks.end());
            if (it != g_rep.checks.end()) {
                ++g_rep.checked;
                if (replay_checkpoint(chain) != it->second) {
                    std::fprintf(stderr, "[replay] DIFFERENT: the game went another way between frame %llu and frame %llu (the checkpoint at %llu differs)\n",
                                 static_cast<unsigned long long>(g_rep.last_good), static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(g_frames));
                    if (!g_options.replay_continue) {
                        replay_error(3, "the replay went another way");
                        return;
                    }
                    g_rep.first_bad = g_frames;
                } else {
                    g_rep.last_good = g_frames;
                }
            }
        }
        if (g_frames >= g_rep.end && g_rep.first_bad) {
            std::fprintf(stderr, "[replay] played on to frame %llu as asked (--replay-continue); the game went another way at the checkpoint of frame %llu\n",
                         static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(g_rep.first_bad));
            replay_error(3, "the replay is over, another way");
        } else if (g_frames >= g_rep.end) {
            std::fprintf(stderr, "[replay] same to the end: frames %llu to %llu, %llu checkpoints all equal\n", static_cast<unsigned long long>(g_rep.began),
                         static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(g_rep.checked));
            // VBlank still owns this frame. Its presentation and device
            // fence must precede the normal halt, just like --frames.
            g_rep.finished = true;
            g_rep.status = 0;
        }
        return;
    }
    if (!recording_active()) return;
    g_rec.last_frame = g_frames;
    try {
        g_rec.flush_misses();
        auto sample = capture_frame_digest(g_frames);
        const bool flush = ++g_rec.unflushed >= kFlushEvery;
        if (!g_rec.sink->post(std::move(sample), std::exchange(g_rec.pad_lines, {}), flush))
            (void)recording_active();
        if (flush) g_rec.unflushed = 0;
    } catch (const std::bad_alloc &) {
        recording_error("store checkpoint for", ENOMEM);
    } catch (const std::system_error &error) {
        recording_error("store checkpoint for", error.code());
    }
}

// run_*.inputs: only the newest few are kept
void prune_runs() {
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    std::error_code error;
    for (fs::directory_iterator it(states_dir(), error), end; !error && it != end; it.increment(error)) {
        const std::string name = os::utf8(it->path().filename());
        if (name.size() > 14 && name.compare(0, 4, "run_") == 0 && name.compare(name.size() - 7, 7, ".inputs") == 0) {
            std::error_code time_error;
            found.emplace_back(fs::last_write_time(it->path(), time_error), it->path());
        }
    }
    std::sort(found.begin(), found.end());
    for (std::size_t i = 0; i + kKeepRuns < found.size(); ++i) {
        fs::remove(found[i].second, error);
        fs::remove(with_suffix(found[i].second, ".ps2"), error);
    }
}

// Record the emulated RTC epoch once so guest clock reads are repeatable.
void pin_rtc() {
    if (g_options.rtc_epoch) return;
    const std::uint64_t wall = static_cast<std::uint64_t>(std::time(nullptr)), played = now() / kEeClock;
    g_options.rtc_epoch = wall > played ? wall - played : wall;
}

void record_run_start() {
    if (!g_options.record_path.empty() || g_options.auto_record) pin_rtc();
    if (!g_options.record_path.empty()) {
        record_start(os::path(g_options.record_path), os::path(g_options.load_state_path), CardAt::own);
        return;
    }
    if (!g_options.auto_record) return;
    prune_runs();
    record_start(states_dir() / ("run_" + os::local_file_stamp() + "_" + frame_text(g_frames) + ".inputs"), os::path(g_options.load_state_path), CardAt::own);
}

// A recording belongs to a state: <state>.inputs. The one before it (the attempt that ended with a quick load) is kept as <state>.prev.inputs.
void record_for_state(const fs::path &state_file, CardAt card_at) {
    if (!g_options.auto_record || !g_options.record_path.empty()) return;
    record_stop();
    std::error_code error;
    const fs::path file = with_suffix(state_file, ".inputs");
    if (fs::exists(file, error)) {
        // Never rotate a recording away from its still-pending card copy.
        if (!worker().drain(10000)) {
            g_rec.path = file;
            recording_error("rotate", std::make_error_code(std::errc::timed_out));
            return;
        }
        fs::rename(file, with_suffix(state_file, ".prev.inputs"), error);
        if (error) {
            g_rec.path = file;
            recording_error("rotate", error);
            return;
        }
        fs::rename(with_suffix(file, ".ps2"), with_suffix(state_file, ".prev.inputs.ps2"), error);
    }
    record_start(file, state_file, card_at);
}
