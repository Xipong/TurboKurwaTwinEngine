constexpr std::size_t kKeepQuick = 20;           // quick saves kept in the states folder

// quick_<date>_<time>_f<frame>.state, oldest first. By the time the file was written, not by its name: the clock of the PC goes back
// an hour once a year, and the names of that hour would sort before the ones of the hour before.
std::vector<fs::path> quick_states(const fs::path &dir, std::error_code *scan_error = nullptr) {
    struct Entry {
        fs::file_time_type written;
        QuickName name;
        fs::path path;
        auto operator<=>(const Entry &) const = default;
    };
    std::vector<Entry> found;
    std::error_code error;
    for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
        const std::string name = os::utf8(it->path().filename());
        if (name.size() <= 12 || name.compare(0, 6, "quick_") != 0 || name.compare(name.size() - 6, 6, ".state") != 0) continue;
        // F8 selection and F5 retention must agree on real save files.
        // Unknown timestamps must not sort first and evict a valid save.
        std::error_code file_error;
        if (!fs::is_regular_file(it->symlink_status(file_error))) continue;
        const auto written = it->last_write_time(file_error);
        if (!file_error) found.push_back({written, quick_name(std::string_view(name).substr(0, name.size() - 6)), it->path()});
    }
    if (scan_error) *scan_error = error;
    if (error) return {}; // never load or prune from a partial enumeration
    std::sort(found.begin(), found.end());
    std::vector<fs::path> paths;
    for (auto &entry : found) paths.push_back(std::move(entry.path));
    return paths;
}

// keeps the newest kKeepQuick quick saves; each one's card copy goes with it. Also clears the half-written files that a run which
// was ended in the middle of a write left behind (this runs on the writing thread, so none of them is being written now).
void prune(const fs::path &dir) {
    std::vector<fs::path> all = quick_states(dir);
    std::error_code error;
    for (std::size_t i = 0; i + kKeepQuick < all.size(); ++i) {
        if (!fs::remove(all[i], error)) continue;
        for (const auto *suffix : {".ps2", ".inputs", ".prev.inputs", ".inputs.ps2", ".prev.inputs.ps2"}) {
            const auto copy = with_suffix(all[i], suffix);
            if (fs::is_regular_file(fs::symlink_status(copy, error))) fs::remove(copy, error);
        }
    }
    for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
        const std::string name = os::utf8(it->path().filename());
        std::error_code remove_error;
        if (name.starts_with("quick_") && name.ends_with(".tmp") && fs::is_regular_file(it->symlink_status(remove_error)))
            fs::remove(it->path(), remove_error);
    }
}

// A state does not hold the memory card, so a quick save has a copy of the card beside it (<state>.ps2). Loading a state never
// changes the card: a player who goes back to an older state must keep the saves made since. This says so in the log when the
// card in use differs from the copy, and returns a short text for the window (empty when they are the same or there is no copy).
std::string card_note(const fs::path &state_file) {
    if (g_options.memcard_path.empty()) return {};
    const fs::path copy = with_suffix(state_file, ".ps2");
    std::vector<std::uint8_t> saved;
    if (!read_whole(copy, saved) || !iop::sio2::card_differs(saved)) return {};
    std::fprintf(stderr, "[state] note: the memory card is not the one that was in use when %s was saved.\n", os::utf8(state_file.filename()).c_str());
    std::fprintf(stderr, "[state]       The card was not changed, so saves made since then stay on it. To go back to the card of that\n");
    std::fprintf(stderr, "[state]       moment, close the game and copy %s over %s.\n", os::utf8(copy).c_str(), g_options.memcard_path.c_str());
    return "memory card left as it is";
}

void write_quick_save(const fs::path &dir, std::vector<std::uint8_t> bytes) {
    const std::string name = unique_name(dir, "quick_" + os::local_file_stamp() + "_" + frame_text(g_frames));
    if (name.empty()) return save_notice(SaveResult::failed, "cannot choose a free quick save name");
    std::vector<std::uint8_t> card;
    const bool has_card = memory_card_image(card, true);
    const fs::path file = dir / (name + ".state");
    if (!worker().post([file, bytes = std::move(bytes), card = std::move(card), has_card]() {
        std::string why;
        if (!write_whole(file, bytes.data(), bytes.size(), why)) {
            save_notice(SaveResult::failed, why);
            return;
        }
        if (has_card && !write_whole(with_suffix(file, ".ps2"), card.data(), card.size(), why)) std::fprintf(stderr, "[keys] the card copy was not written: %s\n", why.c_str());
        prune(file.parent_path());
        std::fprintf(stderr, "[state] quick save %s (%s)\n", os::utf8(file).c_str(), megabytes(bytes.size()).c_str());
        save_notice(SaveResult::saved);
    })) {
        save_notice(SaveResult::busy);
        return;
    }
    record_for_state(file, CardAt::state);
}
