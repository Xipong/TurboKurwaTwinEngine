// Included inside ps2, after the machine checkpoint. Game bindings provide
// the optional live profile, frame source and localized notices.
namespace quick {
namespace fs = std::filesystem;

fs::path base_dir() {
    const auto &path = g_options.quick_dir.empty() ? g_options.user_data_dir : g_options.quick_dir;
    const auto root = path.empty() ? fs::path(".") : os::path(path);
    std::error_code error;
    const auto full = fs::absolute(root, error);
    return error ? root : full.lexically_normal();
}

fs::path states_dir() { return base_dir() / "states"; }

#include "quick_keys.inc"

using Clock = std::chrono::steady_clock;

ReportFrames g_report_frames;

std::int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

bool read_report_picture(const ReportPicture &picture, auto &pixels, auto &w, auto &h) {
    return graphics::display(picture, pixels, w, h);
}

#include "quick_capture.inl"

// ---- messages for the player ----

std::mutex g_notice_lock;
QuickNotice g_notice;
bool g_notice_fresh = false;

void notice(QuickKey key, int kind, const std::string &text, std::string_view translation = {}) {
    {
        std::lock_guard<std::mutex> hold(g_notice_lock);
        g_notice = {text, kind, key, translation};
        g_notice_fresh = true;
    }
    std::fprintf(stderr, "[keys] %s\n", text.c_str());
}

fs::path reports_dir() { return base_dir() / "reports"; }

// One bounded file writer; only the process owner may terminate on timeout.
std::atomic<bool> g_file_shutdown_failed{false};

Worker &worker() {
    static Worker w;
    return w;
}

#include "quick_checkpoint.inl"
#include "quick_replay.inl"

void save_notice(SaveResult result, const std::string &why = {}) {
    switch (result) {
    case SaveResult::saved: notice(QuickKey::save, 1, "Saved (F5)", messages.saved); break;
    case SaveResult::failed: notice(QuickKey::save, 4, "Could not save (F5): " + why, messages.save_failed); break;
    case SaveResult::busy: notice(QuickKey::save, 4, "File writer busy; retry F5", messages.writer_busy); break;
    }
}

#include "quick_saves.inl"

void save(const QuickSlot &slot) {
    // Refuse a backlog before allocating a second full machine snapshot.
    if (!worker().drain(0) || !worker().available()) {
        g_save.reset();
        notice(QuickKey::save, 4, "Previous file write still pending; retry F5", messages.write_pending);
        return;
    }
    const fs::path dir = slot.directory();
    std::error_code error;
    fs::create_directories(dir, error);
    if (error) {
        g_save.reset();
        notice(QuickKey::save, 4, "Could not save: no folder " + os::utf8(dir), messages.no_folder);
        return;
    }
    state::Writer w;
    std::string why;
    switch (g_save.capture(w, why, slot.layout())) {
    case Serialized::requeued: return;
    case Serialized::failed: return save_notice(SaveResult::failed, why);
    case Serialized::done: write_quick_save(dir, std::move(w.out)); break;
    }
}

void load(const QuickSlot &slot) {
    // A just-requested save must finish before choosing the newest file.
    if (!worker().drain(10000)) {
        g_load.reset();
        notice(QuickKey::load, 4, "Could not load (F8): a save is still being written", messages.load_pending);
        return;
    }
    std::error_code scan_error;
    const auto all = quick_states(slot.directory(), &scan_error);
    if (all.empty()) {
        g_load.reset();
        if (scan_error && scan_error != std::errc::no_such_file_or_directory) {
            notice(QuickKey::load, 4, "Cannot list quick saves (F8): " + scan_error.message(), messages.read_failed);
            return;
        }
        notice(QuickKey::load, 4, "No quick save yet. Press F5 to make one.", messages.no_save);
        return;
    }
    const auto &file = all.back();
    std::vector<std::uint8_t> data;
    std::string why;
    LoadResult result;
    if (read_whole(file, data)) result = restore_quick_state(slot.layout(), data, why);
    else {
        g_load.reset();
        why = "cannot read the file";
        result = LoadResult::refused;
    }
    switch (result) {
    case LoadResult::requeued: return;
    case LoadResult::refused:
        return notice(QuickKey::load, 4, "Could not load " + os::utf8(file.filename()) + ": " + why, messages.read_failed);
    case LoadResult::failed:
        return notice(QuickKey::load, 4, "Could not load (F8): " + why, messages.load_failed);
    case LoadResult::rolled_back:
        return notice(QuickKey::load, 4, "Could not load the quick save; the game goes on where it was", messages.rolled_back);
    case LoadResult::halted:
        return notice(QuickKey::load, 4, "The quick load failed and the game cannot go on", messages.halted);
    case LoadResult::loaded: break;
    }
    record_for_state(file, CardAt::own);
    std::fprintf(stderr, "[state] quick load %s (frame %llu)\n", os::utf8(file).c_str(), static_cast<unsigned long long>(g_frames));
    const std::string note = card_note(file);
    notice(QuickKey::load, 2, note.empty() ? "Loaded (F8)" : "Loaded (F8) - " + note,
           note.empty() ? messages.loaded : messages.card_unchanged);
}

void report_notice(int kind, const std::string &text) { notice(QuickKey::report, kind, text); }
#include "quick_report_write.inl"

void report(const std::shared_ptr<ReportShot> &shot, bool emergency,
            const QuickSlot &slot = {}, const char *blocked = nullptr) {
    if (!worker().available()) {
        if (!emergency) g_report.reset();
        report_notice(4, "File writer busy; retry F9");
        return;
    }
    std::vector<std::uint8_t> image;
    std::string why;
    if (!emergency) {
        if (blocked) {
            g_report.reset();
            why = blocked;
        } else {
            state::Writer w;
            const auto result = g_report.capture(w, why, slot.layout());
            if (result == Serialized::requeued) return;
            if (result == Serialized::done) image = std::move(w.out);
        }
        if (image.empty()) std::fprintf(stderr, "[keys] the report has no save state: %s\n", why.c_str());
    }
    write_report(shot, emergency, std::move(image), why, slot.description(), report_label, report_source());
}

// every frame, on the emulation thread: true when a key is waiting to be served
bool vblank_tick() {
    g_report_frames.note();
    return g_requests.load(std::memory_order_relaxed) != 0;
}

// on the emulation thread, at the safe point
void service() {
    const auto [want, shot] = claim_requests();
    if (!want) return;
    const auto start = Clock::now();
    // Decide on the EE thread, once for all keys. A refused checkpoint
    // still allows F9 to collect a picture, card and diagnostic context.
    QuickSlot slot;
    const auto [why, translated] = slot.admit();
    if (want & kReport) report(shot, false, slot, why);
    if (why && (want & (kSave | kLoad))) {
        g_save.reset();
        g_load.reset();
        notice(want & kLoad ? QuickKey::load : QuickKey::save, 4,
               std::string("F5/F8 unavailable: ") + why, translated);
        return;
    }
    if (want & kSave) save(slot);
    if (want & kLoad) load(slot);
    std::fprintf(stderr, "[keys] the game stood still for %.0f ms\n", std::chrono::duration<double, std::milli>(Clock::now() - start).count());
}

// the emulation is over: the files that are still being written are finished
bool finish() {
    record_stop();
    if (!worker().stop_for(20000)) {
        g_file_shutdown_failed.store(true,std::memory_order_release);
        std::fprintf(stderr,"[keys] file writer shutdown timed out; pending quick files may be incomplete\n");
        return false;
    }
    return !g_record_failed;
}

}  // namespace quick

bool quick_file_shutdown_failed() noexcept {
    return quick::g_file_shutdown_failed.load(std::memory_order_acquire);
}

#include "quick_playback.inl"

void quick_request(QuickKey key) {
    unsigned bit = quick::kSave;
    const char *text = "Saving (F5)...";
    std::string_view translation = quick::messages.saving;
    if (key == QuickKey::load) {
        bit = quick::kLoad;
        text = "Loading (F8)...";
        translation = quick::messages.loading;
    } else if (key == QuickKey::report) {
        bit = quick::kReport;
        text = "Writing a report (F9)...";
        translation = {};
    }
    // Publish progress before the EE can post a terminal result for this key.
    quick::notice(key, 0, text, translation);
    quick::post_request(bit);
}

bool quick_notice(QuickNotice &out) {
    std::lock_guard<std::mutex> hold(quick::g_notice_lock);
    if (!quick::g_notice_fresh) return false;
    out = quick::g_notice;
    quick::g_notice_fresh = false;
    return true;
}

// The window thread calls this in its loop. A request that the emulation does not answer for a few seconds means the game hangs
// inside the runner: the report is then written from here (without a save state), which is the case F9 matters most in.
void quick_watchdog() {
    const auto [dropped, shot] = quick::claim_expired(quick::now_ms());
    if (dropped & quick::kReport) quick::report(shot, true);
    if (dropped & (quick::kSave | quick::kLoad))
        quick::notice(dropped & quick::kLoad ? QuickKey::load : QuickKey::save, 4,
                      "The game does not answer; nothing was saved or loaded",
                      quick::messages.timed_out);
}

std::string quick_newest_state() {
    const std::vector<std::filesystem::path> all = quick::quick_states(quick::states_dir());
    return all.empty() ? std::string() : os::utf8(all.back());
}

std::string quick_folder(const char *kind) { return os::utf8(quick::base_dir() / kind); }
