#pragma once

// Process services used by both windowed and headless players.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include "runner/launch.hpp"
#include "big_stack_thread.hpp"
#include "bounded_log.hpp"
#include "crash.hpp"
#include "ps2/crash.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"
#include "ps2/terminal_log.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <timeapi.h>
#include <shellapi.h>
#else
#include <cerrno>
#include <unistd.h>
#include <fcntl.h>
#endif

namespace host_runner {
#ifdef _WIN32
// On Windows ps2run is a window (GUI) program, so a double-click or a shortcut opens no console window. Such a program starts
// with no stdout or stderr unless its parent handed it a pipe or a file. This gives the output back where there is one:
//   - a stream the parent passed (a pipe, a file, NUL: port.sh, report.py, autotests.py, `> log.txt`) is used as it is;
//   - otherwise the program joins the console of its parent (cmd, PowerShell, Windows Terminal), so the log shows there;
//   - with no console either (double-click, shortcut, the app) the stream goes to NUL, so a write is harmless.
inline bool has_std_handle(DWORD which) {
    const HANDLE h = GetStdHandle(which);
    return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}

inline void connect_stream(std::FILE *stream, DWORD which, bool console) {
    // the C stream (printf, std::cerr) and the Windows handle (code that writes to it directly, like the Vulkan backend) both move
    const char *target = console ? "CONOUT$" : "NUL";
    if (!std::freopen(target, "wb", stream)) std::freopen("NUL", "wb", stream);
    const wchar_t *wide_target = console ? L"CONOUT$" : L"NUL";
    HANDLE h = CreateFileW(wide_target, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) SetStdHandle(which, h);
}

inline void connect_output() {
    const bool need_out = !has_std_handle(STD_OUTPUT_HANDLE), need_err = !has_std_handle(STD_ERROR_HANDLE);
    if (need_out || need_err) {
        // joins the console of the parent; "access denied" means this process has a console already. No console at all
        // (double-click, shortcut, a program without a window) fails here, and the missing streams go to NUL.
        const bool console = AttachConsole(ATTACH_PARENT_PROCESS) || GetLastError() == ERROR_ACCESS_DENIED;
        if (need_out) connect_stream(stdout, STD_OUTPUT_HANDLE, console);
        if (need_err) connect_stream(stderr, STD_ERROR_HANDLE, console);
    }
    // binary, so a log line ends in LF like on Linux (a stream without a descriptor has none to set)
    for (std::FILE *stream : {stdout, stderr}) {
        const int fd = _fileno(stream);
        if (fd >= 0) _setmode(fd, _O_BINARY);
    }
}
#endif

// While a window is open the runner's log (stderr) is kept in two more places: in memory (the last lines go into an F9 report) and
// in a file, logs\ps2run_<date>_<time>.log in the user data directory (the newest 10 are kept). A program started by a double-click or a
// shortcut has no console, so without the file nobody could read what it said before it crashed. The log still reaches the
// original stderr (the console, a pipe, a file the parent passed, or nothing) as before and in the same order: stderr is pointed at
// a pipe, and a thread passes what comes out of it on.
class LogTee {
public:
    ~LogTee() { stop(); }

    bool start(const std::filesystem::path &folder) {
        if (active_) return true;
        // Save stderr before opening any file: a closed descriptor could be reused by the log itself.
        int fds[2];
#ifdef _WIN32
        // connect_output() can reopen stderr on a descriptor other than 2.
        err_fd_ = _fileno(stderr);
        if (err_fd_ < 0) {
            std::freopen("NUL", "wb", stderr);
            err_fd_ = _fileno(stderr);
        }
        saved_ = err_fd_ < 0 ? -1 : _dup(err_fd_);
        const bool pipe_ready = saved_ >= 0 && _pipe(fds, 1 << 20, _O_BINARY | _O_NOINHERIT) == 0;
#else
        err_fd_ = fileno(stderr);
        saved_ = err_fd_ < 0 ? -1 : dup(err_fd_);
        const bool pipe_ready = saved_ >= 0 && pipe(fds) == 0;
#endif
        if (!pipe_ready) {
            if (saved_ >= 0) close_fd(saved_);
            return false;
        }
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        std::vector<std::filesystem::path> old;
        for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
            const std::string name = ps2::os::utf8(it->path().filename());
            if (name.rfind("ps2run_", 0) == 0 && name.size() > 4 && name.compare(name.size() - 4, 4, ".log") == 0) old.push_back(it->path());
        }
        std::sort(old.begin(), old.end());
        for (std::size_t i = 0; i + 9 < old.size(); ++i) std::filesystem::remove(old[i], error);
        const auto stamp = ps2::os::local_file_stamp();
        // two runs that start in the same second must not share a file
        std::filesystem::path file = folder / (std::string("ps2run_") + stamp + ".log");
        for (int n = 2; std::filesystem::exists(file, error) && n < 100; ++n) file = folder / (std::string("ps2run_") + stamp + "_" + std::to_string(n) + ".log");
        path_ = ps2::os::utf8(file);
        if (!redirect_stderr(fds[1])) {
            for (const int fd : {fds[0], fds[1], saved_}) close_fd(fd);
            return false;
        }
        read_fd_ = fds[0];
        write_fd_ = fds[1];
        active_ = true;
        file_ = ps2::os::open(path_, "ab");
        try {
            thread_ = std::thread([this] { pump(); });
        } catch (const std::system_error &) {
            stop();
            return false;
        }
        if (!file_) std::fprintf(stderr, "[log] cannot write to %s\n", ps2::os::utf8(folder).c_str());
        else std::fprintf(stderr, "[log] this log is also written to %s\n", path_.c_str());
        return true;
    }

    // Like flush(), and when the copy thread has not got to the line in time (it is slow or stuck, for example while a virus scanner
    // holds the file), `last` is appended to the log file from here, so a crash line is in the file even then. Used by the crash handlers.
    void flush_or_write(int wait_ms, const char *last, std::size_t size) {
        if (!active_) return;
        if (flush(wait_ms)) return;
        if (path_.empty() || !size || !local_.reserve_emergency(1 + size)) return;
#ifdef _WIN32
        const HANDLE h = CreateFileW(ps2::os::path(path_).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        WriteFile(h, "\n", 1, &written, nullptr);
        WriteFile(h, last, static_cast<DWORD>(size), &written, nullptr);
        CloseHandle(h);
#else
        const int fd = open(path_.c_str(), O_WRONLY | O_APPEND);
        if (fd < 0) return;
        const ssize_t separator = write(fd, "\n", 1);
        (void)separator;
        const ssize_t ignored = write(fd, last, size);
        (void)ignored;
        close(fd);
#endif
    }

    // Everything written so far has been passed on and recorded when this returns (or wait_ms has passed). It takes no lock, so it
    // is safe in a crash handler even when the thread that crashed was holding one.
    bool flush(int wait_ms) {
        if (!active_) return true;
        const std::uint64_t want = ++sent_;
        put(write_fd_, kMarker.data(), kMarker.size());
        for (int waited = 0; seen_.load() < want && waited < wait_ms; ++waited) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return seen_.load() >= want;
    }

    // stderr goes straight to where it went before; the file is closed. Safe to call twice.
    void stop() {
        if (!active_) return;
        if (thread_.joinable()) {
            std::fflush(stderr);
            flush(500);
        }
        active_ = false;
        if (!redirect_stderr(saved_)) close_fd(err_fd_);
        close_fd(write_fd_);
        if (thread_.joinable()) thread_.join();
        close_fd(read_fd_);
        close_fd(saved_);
        if (file_) std::fclose(file_);
        file_ = nullptr;
    }

    std::string tail(std::size_t lines) {
        std::lock_guard<std::mutex> hold(m_);
        std::string out;
        for (std::size_t i = ring_.size() > lines ? ring_.size() - lines : 0; i < ring_.size(); ++i) out += ring_[i] + "\n";
        return out + partial_;
    }

    std::string head(std::size_t lines) {
        std::lock_guard<std::mutex> hold(m_);
        std::string out;
        for (std::size_t i = 0; i < head_.size() && i < lines; ++i) out += head_[i] + "\n";
        return out;
    }

private:
    // The marker acknowledges all preceding bytes and stays out of log output.
    static constexpr std::string_view kMarker = "\x1e<ps2run-log-flush>\x1e\n";
    static constexpr std::size_t kRingLines = 600, kHeadLines = 100;

    static void close_fd(int fd) {
#ifdef _WIN32
        _close(fd);
#else
        close(fd);
#endif
    }

    bool redirect_stderr(int fd) const {
#ifdef _WIN32
        if (_dup2(fd, err_fd_) != 0) return false;
        _setmode(err_fd_, _O_BINARY);
        SetStdHandle(STD_ERROR_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(err_fd_)));
#else
        while (dup2(fd, err_fd_) < 0)
            if (errno != EINTR) return false;
#endif
        return true;
    }

    static void put(int fd, const char *data, std::size_t size) {
        while (size) {
#ifdef _WIN32
            const int n = _write(fd, data, static_cast<unsigned>(std::min<std::size_t>(size, 1u << 20)));
#else
            const ssize_t n = write(fd, data, size);
            if (n < 0 && errno == EINTR) continue;
#endif
            if (n <= 0) return;
            data += n;
            size -= static_cast<std::size_t>(n);
        }
    }

    void pump() {
        ps2::crash::enter_thread(ps2::crash::Thread::Log);
        char buffer[8192];
        std::size_t pending = 0;
        for (;;) {
#ifdef _WIN32
            const int n = _read(read_fd_, buffer + pending, sizeof buffer - pending);
#else
            const ssize_t n = read(read_fd_, buffer + pending, sizeof buffer - pending);
            if (n < 0 && errno == EINTR) continue;
#endif
            if (n <= 0) {
                if (pending) record({buffer, pending});
                if (file_) local_.flush(file_);
                return;
            }
            std::string_view chunk(buffer, pending + static_cast<std::size_t>(n));
            for (auto at = chunk.find(kMarker); at != std::string_view::npos; at = chunk.find(kMarker)) {
                if (at) record(chunk.substr(0, at));
                chunk.remove_prefix(at + kMarker.size());
                if (file_) local_.flush(file_);
                ++seen_;
            }
            // Pipe reads can split a marker. Retain only a matching suffix.
            pending = std::min(chunk.size(), kMarker.size() - 1);
            while (pending && !kMarker.starts_with(chunk.substr(chunk.size() - pending))) --pending;
            const auto used = chunk.size() - pending;
            if (used) record(chunk.substr(0, used));
            if (pending) std::memmove(buffer, chunk.data() + used, pending);
        }
    }

    void record(std::string_view part) {
        put(saved_, part.data(), part.size());
        std::lock_guard<std::mutex> hold(m_);
        if (file_) local_.record(file_, part);
        for (const char c : part) {
            if (c != '\n') {
                if (partial_.size() < 4000) partial_ += c;
                continue;
            }
            if (!partial_.empty() && partial_.back() == '\r') partial_.pop_back();
            if (head_.size() < kHeadLines) head_.push_back(partial_);
            ring_.push_back(std::move(partial_));
            partial_.clear();
            if (ring_.size() > kRingLines) ring_.pop_front();
        }
    }

    bool active_ = false;
    int read_fd_ = -1, write_fd_ = -1, saved_ = -1, err_fd_ = 2;
    std::FILE *file_ = nullptr;
    std::string path_;
    std::thread thread_;
    std::mutex m_;
    std::atomic<std::uint64_t> sent_{0}, seen_{0};
    ps2::host::BoundedLog local_;
    std::deque<std::string> ring_;
    std::vector<std::string> head_;
    std::string partial_;
};

inline LogTee g_log;

// After a crash the card is never written over the card file (the card in memory may be half of a save, or damaged): the newest
// card, if it changed since the file was last written, goes to "<card>.crash.ps2" beside it. This saves it and puts the line about
// it into `line` (snprintf only: no allocation, no stream lock), returning the line's length, 0 for none.
inline int crash_card_line(char *line, std::size_t size) {
    const char *where = nullptr;
    int length = 0;
    switch (ps2::save_memory_card_after_crash(&where)) {
    case 1:
        length = std::snprintf(line, size, "[mc] the card changed less than a second before the crash; that newest card is kept in %s (the card file keeps the last card written normally)\n", where);
        break;
    case 2: length = std::snprintf(line, size, "[mc] the card was being changed when the program crashed; the card file keeps the last card written normally\n"); break;
    case 3: length = std::snprintf(line, size, "[mc] the card changed before the crash, but no copy could be written; the card file keeps the last card written normally\n"); break;
    default: break;
    }
    return length < 0 ? 0 : std::min<int>(length, static_cast<int>(size) - 1);
}

#ifdef _WIN32
// The memory card file is written when the game saves (50 frames after its last write) and again whenever the game ends. These
// two cover the ways a Windows program can be ended from outside while it is running:
//   - Ctrl+C, Ctrl+Break or closing the console window the program was started from (it is told, then given a few seconds):
//     the card file is written, as when the window is closed (unless a card command is in the middle of a page right then);
//   - a crash (an unhandled exception in the program itself): the newest card goes beside the card file, never over it
//     (crash_card_line, from after_crash).
// Both then let the system do what it would have done anyway: the program ends.
inline BOOL WINAPI on_console_event(DWORD) {
    ps2::flush_memory_card(true);
    return FALSE;
}
#else
// Linux and macOS: the memory card is not written inside the signal handler: almost nothing is safe there (an abort from a damaged heap
// comes while the allocator's lock is held, and the first allocation would hang the program instead of ending it). A helper thread,
// started with the handlers, waits on a pipe; after_crash wakes it with one byte (write() is safe in a handler) and waits up to two
// seconds for it. After SIGHUP (the terminal was closed, as Ctrl+C) the helper writes the card file as usual; after a crash or an abort
// it puts the newest card beside the card file, never over it (crash_card_line). SIGINT and SIGTERM are SDL's: it turns them into
// "window closed". SIGKILL (the compositor's "not responding" window, `hyprctl kill`) cannot be caught; a run that ends with neither
// "[ee] stopped after ..." nor a [crash] line has had one.
inline int g_card_wake[2] = {-1, -1};
inline std::atomic<int> g_card_done{0};  // lock-free, so the handler may read it

inline void card_helper() {
    char what = 0;
    for (;;) {
        const ssize_t got = read(g_card_wake[0], &what, 1);
        if (got == 1) break;
        if (got < 0 && errno == EINTR) continue;
        return;
    }
    if (what == 'h') ps2::flush_memory_card(true);
    else {
        char line[640];
        const int length = crash_card_line(line, sizeof line);
        if (length > 0) {
            ssize_t ignored = write(2, line, static_cast<std::size_t>(length));
            (void)ignored;
        }
    }
    g_card_done.store(1);
}

inline void start_card_helper() {
    if (pipe(g_card_wake) == 0) std::thread(card_helper).detach();
    else g_card_wake[0] = g_card_wake[1] = -1;
}
#endif

// What a crash does after host/crash.cpp has written its lines: the newest memory card is kept beside the card file
// (a closed terminal writes the card file as usual), and the log copy gets everything; if the copy thread is stuck (or is the thread
// that crashed), the report's lines go into the log file from here. Only file handles and fixed buffers: another thread may hold a lock.
inline void after_crash([[maybe_unused]] bool crashed, [[maybe_unused]] const char *report, [[maybe_unused]] std::size_t size) {
    static char all[8192 + 640];
    std::size_t length = 0;
#ifdef _WIN32
    char card[640];
    const int card_length = crash_card_line(card, sizeof card);
    if (card_length > 0) {
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), card, static_cast<DWORD>(card_length), &written, nullptr);
    }
#else
    const char what = crashed ? 'c' : 'h';
    if (g_card_wake[1] >= 0 && write(g_card_wake[1], &what, 1) == 1)
        for (int i = 0; i < 200 && !g_card_done.load(); ++i) {
            struct timespec pause = {0, 10 * 1000 * 1000};
            nanosleep(&pause, nullptr);
        }
    const int card_length = 0;  // the helper wrote its line itself
    const char *card = "";
#endif
    length = std::min(size, sizeof all - 640);
    std::memcpy(all, report, length);
    if (card_length > 0) {
        std::memcpy(all + length, card, static_cast<std::size_t>(card_length));
        length += static_cast<std::size_t>(card_length);
    }
    g_log.flush_or_write(1500, all, length);
}

// One line about the machine for the log, next to the [gpu] lines: a tester's log then says which processor (and how many cores) the speed
// was seen on. The name comes from CPUID on x86 (any system); the core count and the split into fast and small cores (an "efficiency
// class" of Windows) from Windows' own list; elsewhere only the number of logical processors is known.
inline void log_machine() {
    std::string name = "unknown processor";
#if defined(__x86_64__) || defined(__i386__)
    unsigned int regs[12] = {};
    if (__get_cpuid_max(0x80000000u, nullptr) >= 0x80000004u) {
        for (unsigned int i = 0; i < 3; ++i) __cpuid(0x80000002u + i, regs[i * 4], regs[i * 4 + 1], regs[i * 4 + 2], regs[i * 4 + 3]);
        name.assign(reinterpret_cast<const char *>(regs), 48);
        name.resize(std::strlen(name.c_str()));
        const auto first = name.find_first_not_of(' ');
        name = first == std::string::npos ? std::string("unknown processor") : name.substr(first);
    }
#endif
    char detail[160] = "";
    const unsigned int logical = std::thread::hardware_concurrency();
#ifdef _WIN32
    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    std::vector<unsigned char> buffer(bytes);
    int cores = 0, best = -1, fast = 0;
    std::vector<int> classes;
    if (bytes && GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()), &bytes)) {
        for (DWORD at = 0; at < bytes;) {
            const auto *info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(buffer.data() + at);
            if (info->Size == 0) break;
            ++cores;
            classes.push_back(info->Processor.EfficiencyClass);
            best = std::max<int>(best, info->Processor.EfficiencyClass);
            at += info->Size;
        }
        for (const int c : classes) fast += c == best;
    }
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof memory;
    const double gigabytes = GlobalMemoryStatusEx(&memory) ? static_cast<double>(memory.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0) : 0.0;
    if (cores > 0 && fast < cores) std::snprintf(detail, sizeof detail, "%d cores (%d fast, %d small), %u logical processors", cores, fast, cores - fast, logical);
    else if (cores > 0) std::snprintf(detail, sizeof detail, "%d cores, %u logical processors", cores, logical);
    else std::snprintf(detail, sizeof detail, "%u logical processors", logical);
    if (gigabytes > 0.0) std::snprintf(detail + std::strlen(detail), sizeof detail - std::strlen(detail), ", %.0f GB RAM", gigabytes);
#else
    std::snprintf(detail, sizeof detail, "%u logical processors", logical);
#endif
    std::fprintf(stderr, "[cpu] %s: %s\n", name.c_str(), detail);
}

inline std::filesystem::path player_root([[maybe_unused]] const char *argv0) {
#ifdef _WIN32
    wchar_t executable[32768];
    const auto length = GetModuleFileNameW(nullptr, executable, 32768);
    if (!length || length == 32768) return {};
    return std::filesystem::path(executable).parent_path();
#else
    std::error_code ec;
    const auto path = std::filesystem::absolute(ps2::os::path(argv0), ec);
    return ec ? std::filesystem::path{} : path.parent_path();
#endif
}

// The embedded player passes its parsed UTF-8 argument vector directly.
// Only a native process entry point may consult the OS command line.
inline int native_main(int argc, char **argv, int (*run_game)(int, char **),
                       [[maybe_unused]] bool (*prepare)(std::vector<std::string> &) = nullptr) {
#ifdef _WIN32
    // argv is in the ANSI code page and loses every character outside it: take the UTF-16 command line and use it as UTF-8
    std::vector<std::string> utf8_args;
    std::vector<char *> utf8_argv;
    int wide_argc = 0;
    if (wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &wide_argc)) {
        for (int i = 0; i < wide_argc; ++i) utf8_args.push_back(ps2::os::utf8(wide[i]));
        LocalFree(wide);
        if (prepare && !prepare(utf8_args)) return 2;
        for (std::string &a : utf8_args) utf8_argv.push_back(a.data());
        utf8_argv.push_back(nullptr);
        argc = static_cast<int>(utf8_args.size());
        argv = utf8_argv.data();
    }
#endif
    return run_game(argc, argv);
}

inline void initialize() {
    // first: what can go wrong from here on is reported (crash::install), and this thread keeps stack for the report
#ifdef _WIN32
    ps2::host::reserve_crash_stack();
#endif
    crash::install(after_crash);
#ifndef _WIN32
    start_card_helper();
#endif
    ps2::crash::enter_thread(ps2::crash::Thread::Main);
#ifdef _WIN32
    // The runtime uses short SDL/condition-variable waits; request 1 ms timer granularity for Windows pacing.
    // Windows 11 may silently coalesce SDL audio callbacks and EE waits
    // when the game loses visibility. Keep our request local to this process.
    PROCESS_POWER_THROTTLING_STATE timing{};
    timing.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    timing.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    using SetInfo = BOOL(WINAPI *)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    if (auto set = reinterpret_cast<SetInfo>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation")))
        set(GetCurrentProcess(), ProcessPowerThrottling, &timing, sizeof timing);
    timeBeginPeriod(1);
    connect_output();
#endif
}

inline void install_card_handlers() {
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
    std::atexit([] { timeEndPeriod(1); ps2::flush_memory_card(); });
#else
    std::atexit([] { ps2::flush_memory_card(); });
#endif
}

// The window and the threaded headless runner bypass atexit. Stop the
// copy explicitly after every final diagnostic and optional profile write.
inline void start_log(const std::filesystem::path &folder, bool window, void (*finish)() = nullptr) {
    if ((window || ps2::os::env("PS2_LOG_COPY") == "1") && ps2::os::env("PS2_NO_LOG_COPY").empty() &&
        g_log.start(folder)) {
        ps2::terminal_log::preserve = [](const char *line, std::size_t n) { g_log.flush_or_write(300, line, n); };
        ps2::g_options.recent_log = [](std::size_t lines) { return g_log.tail(lines); };
        ps2::g_options.first_log = [](std::size_t lines) { return g_log.head(lines); };
        std::atexit([] { g_log.stop(); });
    }
    ps2::g_options.on_exit = [finish] {
        if (finish) finish();
        g_log.stop();
    };
}

// Only the default portable profile may be created by the host.
inline int configure(Launch &launch, const std::string &user_dir, const char *argv0,
                     bool capture, int (*usage)(), void (*finish)() = nullptr) {
    auto &data_dir = launch.data_dir;
    std::error_code error;
    if (user_dir.empty()) {
        const auto root = player_root(argv0);
        if (root.empty()) return 2;
        data_dir = root / "userdata";
        std::filesystem::create_directories(data_dir, error);
    } else {
        data_dir = std::filesystem::absolute(ps2::os::path(user_dir), error).lexically_normal();
    }
    if (error || !std::filesystem::is_directory(data_dir, error)) {
        std::fprintf(stderr, "[user-data] not a directory: %s\n", ps2::os::utf8(data_dir).c_str());
        return 1;
    }
    launch.machine.user_data_dir = ps2::os::utf8(data_dir);
    if (!launch.options.apply_timing(data_dir, launch.window, launch.machine.max_frames, capture)) return usage();
    install_card_handlers();
    start_log(data_dir / "logs", launch.window, finish);
    return 0;
}

}  // namespace host_runner
