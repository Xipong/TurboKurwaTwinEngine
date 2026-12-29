#pragma once
#include "quick_files.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <initializer_list>

namespace ps2::quick {

inline constexpr std::int64_t kGiveUpMs = 4000;
inline constexpr std::size_t kReportLines = 300;

// The EE publishes simulation frames. An emergency F9 can read the last
// published times on the window thread while the EE is stuck.
class ReportFrames {
    using Clock = std::chrono::steady_clock;
    const Clock::time_point start_;
    std::array<std::atomic<std::int64_t>,1024> times_{};
    std::atomic<std::uint64_t> published_{};
    static std::int64_t ns(Clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
    }
public:
    explicit ReportFrames(Clock::time_point start = Clock::now()) : start_(start) {}

    void note(Clock::time_point when = Clock::now()) {
        const auto n = published_.load(std::memory_order_relaxed);
        times_[n % times_.size()].store(ns(when),std::memory_order_relaxed);
        published_.store(n + 1,std::memory_order_release);
    }

    struct Stats { double elapsed, fps, age; };
    Stats sample(Clock::time_point now) const {
        const auto n = published_.load(std::memory_order_acquire);
        const auto age = [&](std::uint64_t index) {
            const auto time = times_[index % times_.size()].load(std::memory_order_relaxed);
            return std::max(0.0, static_cast<double>(ns(now) - time) / 1e9);
        };
        constexpr double window = 5.0;
        const double elapsed = std::chrono::duration<double>(now - start_).count();
        const double span = std::min(window, elapsed);
        std::uint64_t count = 0;
        while (count < n && count < times_.size() && age(n - 1 - count) < window) ++count;
        return {elapsed, span > 0 ? count / span : 0, n ? age(n - 1) : 0};
    }
};

inline std::string minutes_text(double seconds) {
    char text[48];
    const long total = static_cast<long>(seconds);
    if (total >= 3600) std::snprintf(text, sizeof text, "%ld h %ld min %ld s", total / 3600, (total / 60) % 60, total % 60);
    else std::snprintf(text, sizeof text, "%ld min %ld s", total / 60, total % 60);
    return text;
}

// lines of `text` that start with one of the prefixes, one per line
inline std::string pick_lines(const std::string &text, std::initializer_list<const char *> prefixes) {
    std::string out;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        for (const char *p : prefixes)
            if (line.rfind(p, 0) == 0) {
                out += "    " + line + "\n";
                break;
            }
        at = end + 1;
    }
    return out;
}

struct ReportState {
    std::size_t bytes{};
    std::string description, error;
};

inline std::string report_info(const ReportFrames &times, const auto &options,
                               const char *source_label, const std::string &source,
                               std::uint64_t frame, bool emergency, const std::filesystem::path &dir,
                               bool has_card, bool has_picture, const ReportState &state) {
    std::string t;
    const auto add = [&](const std::string &label, const std::string &value) {
        t += label;
        t.append(label.size() < 18 ? 18 - label.size() : 1, ' ');
        t += value + "\n";
    };
    t += "Problem report of ps2run (pressed F9 in the game window)\n\n";
    add("written:", os::local_file_stamp() + " (local time)");
    const double fps_target = options.pal ? 50.0 : 60.0;
    add("frame:", std::to_string(frame) + " (about " + minutes_text(static_cast<double>(frame) / fps_target) + " of game time)");
    const auto timing = times.sample(std::chrono::steady_clock::now());
    add("time since start:", minutes_text(timing.elapsed));
    char speed[200];
    std::snprintf(speed, sizeof speed, "%.1f frames a second over the last 5 seconds (the game runs at %.0f); the last frame was %.1f s ago", timing.fps, fps_target, timing.age);
    add("speed:", speed);
    add("runner built:", std::string(__DATE__) + " " + __TIME__);
    add(source_label, source);
    add("command line:", options.command_line);
    add("memory card:", options.memcard_path.empty() ? "none" : options.memcard_path);
    add("report folder:", os::utf8(dir));
    t += "\nfiles:\n";
    if (!state.bytes) {
        t += "    (no save state)\n";
        if (!state.error.empty()) t += "    reason: " + state.error + "\n";
    } else {
        t += "    report.state       " + state.description + "\n";
    }
    t += has_card ? "    report.state.ps2   the memory card at that moment\n" : "    (no memory card copy)\n";
    t += has_picture ? "    picture.png        the picture on the screen\n" : "    (no picture)\n";
    t += "    log.txt            the last lines of the runner's log\n";
    if (state.bytes) t += "\nsave state size: " + megabytes(state.bytes) + "\n";
    if (emergency) t += "\nThe emulation did not answer F9 within " + std::to_string(kGiveUpMs / 1000) + " seconds, so this report was written by the window.\nThe game is probably hanging inside the runner.\n";
    const std::string first = options.first_log ? options.first_log(80) : std::string();
    const std::string startup = pick_lines(first, {"[gpu]", "[window]", "[audio] selected output",
        "[audio] default output", "[audio] output unavailable", "[audio] backend unavailable",
        "[audio] invalid PS2_AUDIO_DEVICE", "[pad]"});
    t += "\nfrom the start of the log:\n" + (startup.empty() ? std::string("    (not captured)\n") : startup);
    return t;
}

} // namespace ps2::quick
