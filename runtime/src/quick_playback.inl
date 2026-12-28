bool replay_active() { return quick::g_rep.active; }
int replay_status() { return quick::g_rep.status; }
void record_begin_run() { quick::record_run_start(); }

namespace quick {

// A v1 pad sample has digital face buttons. v2 adds Cross and Square
// pressure, with 255 as the default when loading a v1 recording.
template<class Sample>
bool read_playback(std::FILE *f, auto &r) {
    char line[256];
    const auto read_line = [&] {
        if (!std::fgets(line, sizeof line, f)) return false;
        line[std::strcspn(line, "\r\n")] = 0;
        return true;
    };
    if (!read_line()) return false;
    const std::string_view header(line);
    const unsigned version = header == "ps2-inputs 1" ? 1 : header == "ps2-inputs 2" ? 2 : 0;
    if (!version || version > kRecordingVersion) return false;

    bool checkpoints = false;
    while (read_line()) {
        unsigned long long frame = 0, begin = 0;
        unsigned buttons, a0, a1, a2, a3, l2, r2, conn;
        char name[200];
        int port = 0;
        const std::string_view text(line);
        if (text.starts_with("check-every")) {
            if (checkpoints) return false;
            if constexpr (kRecordingVersion == 1) {
                if (text != kCheckHeader) return false;
            } else {
                char trailing;
                if (std::sscanf(line, "check-every %u slices %u %c", &a0, &a1, &trailing) != 2 ||
                    a0 != kCheckEvery || !a1 || a1 > 4096 || kRamSize % a1) return false;
                r.slices = a1;
            }
            checkpoints = true;
        } else if (text.starts_with("p1") || text.starts_with("p2")) {
            unsigned cross = 255, square = 255;
            const int count = std::sscanf(line, "p%d %llu %x %u %u %u %u %u %u %u %u %u", &port, &frame, &buttons,
                                          &a0, &a1, &a2, &a3, &l2, &r2, &conn, &cross, &square);
            if (count != (version == 2 ? 12 : 10) || port < 1 || port > 2 || cross > 255 || square > 255)
                return false;
            Sample s;
            s.buttons = static_cast<std::uint16_t>(buttons);
            s.axes[0] = static_cast<std::uint8_t>(a0);
            s.axes[1] = static_cast<std::uint8_t>(a1);
            s.axes[2] = static_cast<std::uint8_t>(a2);
            s.axes[3] = static_cast<std::uint8_t>(a3);
            s.l2 = static_cast<std::uint8_t>(l2);
            s.r2 = static_cast<std::uint8_t>(r2);
            s.connected = conn != 0;
            if constexpr (kRecordingVersion == 2) {
                s.cross = static_cast<std::uint8_t>(cross);
                s.square = static_cast<std::uint8_t>(square);
            }
            r.pads[frame].emplace_back(port - 1, s);
            r.end = std::max<std::uint64_t>(r.end, frame);
        } else if (text.starts_with("io-wait")) {
            std::uint64_t first{}, last{};
            const auto number = [](std::string_view token, std::uint64_t &value) {
                const auto end = token.data() + token.size();
                const auto result = std::from_chars(token.data(), end, value);
                return result.ec == std::errc{} && result.ptr == end;
            };
            const auto split = text.find(' ', 8);
            if (!text.starts_with("io-wait ") || split == text.npos ||
                !number(text.substr(8, split - 8), first) || !number(text.substr(split + 1), last) ||
                !first || first > last || (!r.misses.empty() && first <= r.misses.back().second)) return false;
            r.misses.emplace_back(first, last);
        } else if (std::sscanf(line, "h %llu %x", &frame, &a0) == 2) {
            if (kRecordingVersion == 1 && !checkpoints) return false;
            r.checks[frame] = a0;
            r.end = std::max<std::uint64_t>(r.end, frame);
        } else if (std::sscanf(line, "e %llu", &frame) == 1) {
            r.end = std::max<std::uint64_t>(r.end, frame);
        } else if (std::sscanf(line, "start state %199s frame %llu", name, &begin) == 2 || std::sscanf(line, "start power-on frame %llu", &begin) == 1) {
            r.began = begin;
        } else if (text.starts_with("pace") && (text.size() == 4 || std::isspace(static_cast<unsigned char>(text[4])))) {
            auto value = text.substr(4);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
            if (kRecordingVersion == 1 || value != "1") return false;
        } else if (std::sscanf(line, "rtc %llu", &begin) == 1) {
            if (!g_options.rtc_epoch) g_options.rtc_epoch = begin;  // --rtc wins
        }
    }
    return !std::ferror(f) && !r.pads.empty();
}

} // namespace quick

bool replay_begin() {
    std::FILE *f = os::open(g_options.replay_path, "rb");
    if (!f) {
        std::fprintf(stderr, "[replay] cannot open %s\n", g_options.replay_path.c_str());
        quick::g_rep.status = 5;
        return false;
    }
    quick::Replay &r = quick::g_rep;
    const bool valid = quick::read_playback<PadSample>(f, r);
    std::fclose(f);
    if (!valid) {
        std::fprintf(stderr, "[replay] %s is not a recording of this program\n", g_options.replay_path.c_str());
        r.status = 5;
        return false;
    }
    // A v1 recording without misses used to join at the first eligible poll.
    quick::observe_recording_reads([](bool) { return quick::g_rep.read_ready(); });
    r.active = true;
    std::fprintf(stderr, "[replay] %s: frames %llu to %llu, %zu checkpoints\n", g_options.replay_path.c_str(), static_cast<unsigned long long>(r.began),
                 static_cast<unsigned long long>(r.end), r.checks.size());
    return true;
}
