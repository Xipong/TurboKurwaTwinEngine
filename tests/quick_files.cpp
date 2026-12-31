#include "quick_report.hpp"
#include <functional>
#include <memory>
#include <vector>

// Run the production file operations with a synchronous queue, no guest or GPU.
namespace ps2::quick {
namespace fs = std::filesystem;
struct {
    std::string memcard_path, command_line;
    bool pal{};
    std::function<std::string(std::size_t)> recent_log, first_log;
} g_options;
namespace iop::sio2 { bool card_differs(const auto &) { return false; } }
unsigned g_frames = 5;
bool memory_card_image(auto &, bool) { return false; }
struct Writer { bool post(auto run) { run(); return true; } };
Writer worker() { return {}; }
SaveResult saved = SaveResult::busy;
void save_notice(SaveResult value, const std::string & = {}) { saved = value; }
void record_for_state(auto, CardAt) {}
#include "quick_saves.inl"

struct ReportShot {};
unsigned frames_run() { return g_frames; }
fs::path root;
unsigned report_id;
fs::path reports_dir() { return root / ("reports-" + std::to_string(report_id)); }
int result;
void report_notice(int n, const std::string &) { result = n; }
bool take_picture(auto &, auto &, auto &, auto &, bool) { return false; }
bool valid_frame_size(auto &, unsigned, unsigned) { return false; }
std::vector<std::uint8_t> make_png(auto, unsigned, unsigned) { return {}; }
ReportFrames g_report_frames;
struct {
    fs::path path, state;
    CardAt card = CardAt::none;
    std::string error;
    unsigned last_frame = 6;
} g_rec;
bool rec_flush() { return true; }
#include "quick_report_write.inl"
} // namespace ps2::quick

int main() {
    using namespace ps2::quick;
    root = fs::temp_directory_path() / ("quick-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 1;
    int failures = 0;
    const auto check = [&](bool ok, const char *what) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
    };
    const auto states = root / "states";
    fs::create_directory(states);
    const std::string stem = "quick_2026-01-02_03-04-05_f000005";
    const auto stamp = fs::file_time_type::clock::now();
    const auto first = states / (stem + ".state");
    fs::create_directory(states / "quick_backup.state");
    for (int i = 1; i <= 22; ++i) {
        const auto file = states / (unique_name(states, stem) + ".state");
        std::ofstream(file) << i;
        if (i == 1) {
            fs::create_directory(with_suffix(first, ".ps2"));
            std::ofstream(with_suffix(first, ".inputs")) << "old";
        }
        fs::last_write_time(file, stamp);
        prune(states);
        if (i == 10 || i == 22) {
            const auto files = quick_states(states);
            check(!files.empty() && files.back() == file, "F8 chooses latest repeat on equal timestamps");
            check(fs::exists(file), "retention does not delete the new F5 after freeing the first name");
        }
    }
    check(quick_states(states).size() == 20 && fs::is_directory(states / "quick_backup.state"), "20 regular saves");
    check(fs::is_directory(with_suffix(first, ".ps2")) && !fs::exists(with_suffix(first, ".inputs")), "only prune regular companions");
    const auto rewind = states / (unique_name(states, "quick_2026-01-02_03-04-05_f000001") + ".state");
    std::ofstream(rewind) << "rewind";
    fs::last_write_time(rewind, stamp);
    check(quick_states(states).back() == rewind, "F5 after F8 can have a lower frame in the same second");
    const auto older_name = states / "quick_2000-01-02_03-04-05_f000005.state";
    std::ofstream(older_name) << "later";
    fs::last_write_time(older_name, stamp + std::chrono::hours(1));
    check(quick_states(states).back() == older_name, "write time takes precedence over the name");
    for (int n = 1; n <= 99; ++n)
        std::ofstream(states / (stem + (n == 1 ? "" : "_" + std::to_string(n)) + ".state")) << n;
    check(unique_name(states, stem) == stem + "_100", "never overwrite the 99th collision");
    std::ofstream(states / (stem + "_18446744073709551615.state")) << "max";
    check(unique_name(states, stem).empty(), "no collision counter wraparound");
    std::error_code error;
    check(quick_states(older_name, &error).empty() && error && error != std::errc::no_such_file_or_directory,
          "a file blocking the states folder is not an empty profile");
    write_quick_save(older_name, {1});
    check(saved == SaveResult::failed, "unreadable directory cannot select a save name");

    g_rec.path = root / "test.inputs";
    const auto report = [&](CardAt card, int expected, const char *what) {
        ++report_id;
        g_rec.card = card;
        std::ofstream(g_rec.path) << (g_rec.state.empty() ? "start power-on frame 0\n" : "start state base.state frame 5\n")
                                  << (card == CardAt::state ? "card state\n" : card == CardAt::own ? "card file\n" : "card none\n");
        result = 0;
        write_report({}, false, {1}, "", "test", "program:", "demo");
        check(result == expected, what);
        return fs::directory_iterator(reports_dir())->path();
    };
    check(fs::exists(report(CardAt::none, 3, "power-on without a card") / "recording.inputs"), "power-on inputs");
    g_rec.state = root / "base.state";
    const auto missing = report(CardAt::none, 4, "missing recording state fails F9");
    check(!fs::exists(missing / "recording.inputs") && fs::exists(missing / "report.state"), "keep diagnostics, never relabel as power-on");
    std::string bytes;
    check(read_whole(missing / "info.txt", bytes) && bytes.find("cannot copy recording.state") != bytes.npos,
          "report identifies its missing replay dependency");
    fs::create_directory(g_rec.state);
    report(CardAt::none, 4, "failed state copy fails F9");
    fs::remove(g_rec.state);
    std::ofstream(g_rec.state) << "base";
    report(CardAt::none, 3, "state without card");
    report(CardAt::state, 4, "required state card missing");
    std::ofstream(with_suffix(g_rec.state, ".ps2")) << "state card";
    const auto complete = report(CardAt::state, 3, "state and card copied");
    check(read_whole(complete / "recording.state.ps2", bytes) && bytes == "state card", "state card bytes");
    report(CardAt::own, 4, "state card cannot substitute for recording card");
    std::ofstream(with_suffix(g_rec.path, ".ps2")) << "own card";
    const auto own = report(CardAt::own, 3, "own card copied");
    check(read_whole(own / "recording.state.inputs.ps2", bytes) && bytes == "own card", "recording card bytes");
    check(read_whole(own / "recording.state.ps2", bytes) && bytes == "state card", "different state card preserved");
    fs::remove_all(root);
    return failures != 0;
}