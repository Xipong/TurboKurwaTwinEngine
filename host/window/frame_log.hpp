#pragma once
#include "ps2/at1_hitch_history.hpp"
#include "ps2/os.hpp"
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>

namespace host_window {

// The first observation establishes a baseline. A zero counter is a valid
// reading. Source numbers can jump when the user loads a state.
class FrameLog {
public:
    using Counter = std::uint64_t (*)();
    struct Sample {
        std::uint64_t ticks;
        double cpu_seconds, ee_ms;
        std::uint64_t primitives;
    };

    ~FrameLog() { finish(); }
    explicit operator bool() const { return file != nullptr; }

    bool start(const std::string &path, bool deferred, Counter interpreted_calls = nullptr) {
        finish();
        if (path.empty()) return true;
        file = ps2::os::open(path, "wx");
        if (!file) {
            std::fprintf(stderr, "[frame-timing] cannot create a new timing log\n");
            return false;
        }
        if (deferred) {
            constexpr std::size_t capacity = 4 * 1024 * 1024;
            buffer = std::make_unique_for_overwrite<char[]>(capacity);
            if (std::setvbuf(file, buffer.get(), _IOFBF, capacity) != 0) {
                std::fprintf(stderr, "[frame-timing] cannot set the QA timing buffer\n");
                finish();
                return false;
            }
            std::fputs("[frame-timing] QA deferred disk flush enabled\n", stderr);
        }
        interpreted = interpreted_calls;
        std::fprintf(file, "frame wall_ms cpu_ms wait_window_ms wait_sound_ms shapes%s audio_ms ee_cpu_ms\n",
                     interpreted ? " interpreted" : "");
        return true;
    }

    void finish() {
        if (file) std::fclose(file);
        file = nullptr;
        buffer.reset();
        previous.reset();
    }

    void frame(std::uint64_t source, Sample now, std::uint64_t frequency,
               double post_ms, double sound_ms, double queued_ms) {
        const auto calls = interpreted ? interpreted() : 0;
        if (previous) {
            const ps2::hitch_history::Scope row("frame-log-row", "ee", source, 0, 0, std::chrono::milliseconds(1));
            const auto &last = *previous;
            const double ee = last.ee_ms > 0 && now.ee_ms >= last.ee_ms ? now.ee_ms - last.ee_ms : -1;
            char extra[24] = "";
            if (interpreted) std::snprintf(extra, sizeof extra, " %llu", delta(calls, last_calls));
            std::fprintf(file, "%llu %.2f %.2f %.2f %.2f %llu%s %.0f %.3f\n",
                         static_cast<unsigned long long>(source), double(now.ticks - last.ticks) * 1000 / double(frequency),
                         (now.cpu_seconds - last.cpu_seconds) * 1000, post_ms, sound_ms,
                         delta(now.primitives, last.primitives), extra, queued_ms, ee);
        }
        previous = now;
        last_calls = calls;
        if (!buffer && source % 60 == 0) {
            const ps2::hitch_history::Scope flush("frame-log-flush", "ee", source, 0, 0, std::chrono::milliseconds(1));
            std::fflush(file);
        }
    }

private:
    static unsigned long long delta(std::uint64_t now, std::uint64_t last) {
        return now >= last ? now - last : 0;
    }
    std::FILE *file{};
    std::unique_ptr<char[]> buffer;
    std::optional<Sample> previous;
    Counter interpreted{};
    std::uint64_t last_calls{};
};

} // namespace host_window
