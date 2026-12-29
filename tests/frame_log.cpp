#include "window/frame_log.hpp"
#include "../runtime/src/render/queue_stats.hpp"
#include <filesystem>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;
static std::uint64_t calls;
static std::uint64_t count() { return calls; }

static std::string read(const fs::path &path) {
    std::ifstream input(path);
    return std::string(std::istreambuf_iterator<char>{input}, {});
}

int main() {
    // A delayed render wake need not fall exactly two seconds after the last.
    ps2::queue_wait::QueueStats stats;
    stats.posts = 99;
    if (stats.sample(0)) return 9;
    stats.posts = 24;
    stats.bytes = 8 * 1048576;
    stats.sleep_us = 6000;
    if (stats.sample(1'999'999)) return 10;
    auto rates = stats.sample(4'000'000);
    if (!rates || rates->posts != 6 || rates->mib != 2 || rates->sleep_ms != 1.5) return 11;
    if (auto next = stats.sample(6'000'000); !next || next->posts || next->sleep_ms) return 12;

    const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = fs::temp_directory_path() / ("frame-log-" + std::to_string(id));
    if (!fs::create_directory(dir)) return 1;
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove(dir / "timing.txt", ec);
            fs::remove(dir / "extended.txt", ec);
            fs::remove(dir, ec);
        }
    } cleanup{dir};
    const auto basic = dir / "timing.txt", extended = dir / "extended.txt";
    host_window::FrameLog log;
    if (!log.start("", false) || log) return 2;
    if (!log.start(ps2::os::utf8(basic), false) || !log) return 3;
    // A counter starting at zero must not discard the first measured interval.
    log.frame(59, {0, 1, 10, 7}, 1000, 0, 0, 0);
    log.frame(60, {16, 1.125, 12.5, 10}, 1000, 1, 3.5, 40);
    const std::string first =
        "frame wall_ms cpu_ms wait_window_ms wait_sound_ms shapes audio_ms ee_cpu_ms\n"
        "60 16.00 125.00 1.00 3.50 3 40 2.500\n";
    if (read(basic) != first) return 4; // visible at 60 even before finish
    log.finish();
    if (log || log.start(ps2::os::utf8(basic), false) || read(basic) != first) return 5;

    if (!log.start(ps2::os::utf8(extended), true, count)) return 6;
    calls = 3;
    log.frame(59, {100, 1, 0, 4}, 2000, 0, 0, 0);
    calls = 10;
    log.frame(60, {140, 1.25, 10, 9}, 2000, 1, 2, 33);
    if (!read(extended).empty()) return 7;
    calls = 1;
    log.frame(61, {180, 1.25, 1, 0}, 2000, 2, 3, 10);
    log.finish();
    if (read(extended) !=
        "frame wall_ms cpu_ms wait_window_ms wait_sound_ms shapes interpreted audio_ms ee_cpu_ms\n"
        "60 20.00 250.00 1.00 2.00 5 7 33 -1.000\n"
        "61 20.00 0.00 2.00 3.00 0 0 10 -1.000\n") return 8;
}
