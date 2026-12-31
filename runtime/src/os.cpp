// The parts of ps2/os.hpp that need the system's own headers, kept out of the header so that every file that includes it does
// not get windows.h too.
#include "ps2/os.hpp"
#include "ps2/atomic_file.hpp"

#ifndef _WIN32
#include <sys/file.h>
#include <sys/stat.h>
#endif

#include <cstdio>

#ifdef _WIN32
std::uint64_t ps2::os::qpc() noexcept {
    LARGE_INTEGER tick{};
    return QueryPerformanceCounter(&tick) ? static_cast<std::uint64_t>(tick.QuadPart) : 0;
}
#endif

namespace ps2::os {

#ifdef PS2_SAVE_FILES_TEST
// Defined by ps2savetest only. The player has no fault-injection switch.
void cut_before_publish_for_test();
#endif

namespace {

#ifdef _WIN32
std::string system_message(DWORD code) {
    wchar_t *text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                   reinterpret_cast<wchar_t *>(&text), 0, nullptr);
    std::string message = text ? utf8(text) : "error " + std::to_string(code);
    if (text) LocalFree(text);
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == '.')) message.pop_back();
    return message;
}
#endif

}

bool move_replacing(const std::string &from, const std::string &to, std::string *why) {
    const auto error = file_detail::move_replacing(path(from), path(to));
    if (!error) return true;
#ifdef _WIN32
    if (why) *why = system_message(static_cast<DWORD>(error.value()));
#else
    if (why) *why = error.message();
#endif
    return false;
}

bool replace_file(const std::string &target, const void *data, std::size_t size, std::string *why) {
    struct Bytes { const void *data; std::size_t size; } bytes{data,size};
    return replace_file_from(target,[](std::FILE *f,const void *source) noexcept {
        const auto &bytes=*static_cast<const Bytes *>(source);
        return !bytes.size || std::fwrite(bytes.data,1,bytes.size,f)==bytes.size;
    },&bytes,why);
}

bool replace_file_from(const std::string &target, FileWriter writer, const void *source, std::string *why) {
    const std::string temp = target + ".tmp";
    std::FILE *f = open(temp, "wb");
    if (!f) {
        if (why) *why = "cannot create " + temp;
        return false;
    }
    bool ok = writer(f,source);
    ok = std::fflush(f) == 0 && ok;
#ifdef _WIN32
    ok = _commit(_fileno(f)) == 0 && ok;
#else
    ok = fsync(fileno(f)) == 0 && ok;
#endif
    ok = std::fclose(f) == 0 && ok;
    std::error_code error;
    if (!ok) {
        if (why) *why = "cannot write " + temp + " (is the disk full?)";
        std::filesystem::remove(path(temp), error);
        return false;
    }
#ifdef PS2_SAVE_FILES_TEST
    cut_before_publish_for_test();
#endif
    // On Windows a virus scanner often opens a file that was just written for a moment, and the rename then fails with "the file
    // is used by another process" (seen with a 45 MB save state); it is tried again for up to a second.
    std::string failed;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (move_replacing(temp, target, &failed)) return true;
    }
    if (why) *why = "cannot replace " + target + ": " + failed;
    std::filesystem::remove(path(temp), error);
    return false;
}

bool path_without_links(const std::filesystem::path &target) {
    namespace fs = std::filesystem;
    std::error_code error;
    const auto absolute = fs::absolute(target, error);
    return !error && file_detail::unlinked_path(absolute.lexically_normal());
}

bool create_file_once(const std::filesystem::path &target, const void *data, std::size_t size, std::string &why) {
    file_detail::StagedFile temp(target, ".pc-init-");
    try {
        temp.write(data, size);
    } catch (const std::exception &error) {
        why = error.what();
        return false;
    }
#ifdef PS2_SAVE_FILES_TEST
    cut_before_publish_for_test();
#endif
#ifdef _WIN32
    // Deliberately omit REPLACE_EXISTING and COPY_ALLOWED.
    if (!MoveFileExW(temp.name().c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
        why = system_message(GetLastError());
        return false;
    }
    temp.moved();
#else
    // link() fails if any entry won the name, including a dangling link.
    if (::link(temp.name().c_str(), target.c_str()) != 0) {
        why = std::strerror(errno);
        return false;
    }
    temp.discard();
    file_detail::sync_folder(target.parent_path());
#endif
    return true;
}

bool FileLock::take(const std::string &file, bool &busy, std::string &why, bool no_links) {
    release();
    busy = false;
#ifdef _WIN32
    const HANDLE h = CreateFileW(path(file).c_str(), GENERIC_READ | GENERIC_WRITE | (no_links ? DELETE : 0), 0, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL | (no_links ? FILE_FLAG_OPEN_REPARSE_POINT : FILE_FLAG_DELETE_ON_CLOSE), nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        busy = code == ERROR_SHARING_VIOLATION;
        why = system_message(code);
        return false;
    }
    if (no_links) {
        FILE_ATTRIBUTE_TAG_INFO attrs{};
        if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &attrs, sizeof attrs) ||
            (attrs.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            why = "cannot use the lock as a regular, non-reparse file";
            CloseHandle(h);
            return false;
        }
        // Only request removal after verifying that the handle is a regular file.
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof disposition);
    }
    handle_ = reinterpret_cast<std::intptr_t>(h);
    return true;
#else
    const int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | (no_links ? O_NOFOLLOW : 0), 0644);
    if (fd < 0) {
        why = std::strerror(errno);
        return false;
    }
    if (no_links) {
        struct stat info{};
        if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_nlink != 1) {
            why = "cannot use the lock as a regular, unlinked file";
            ::close(fd);
            return false;
        }
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        busy = errno == EWOULDBLOCK;
        why = std::strerror(errno);
        ::close(fd);
        return false;
    }
    if (!no_links) {
        const std::string text = std::to_string(getpid()) + "\n";
        if (ftruncate(fd, 0) == 0 && ::write(fd, text.data(), text.size()) < 0) {}
    }
    handle_ = fd;
    return true;
#endif
}

void FileLock::release() {
    if (handle_ == -1) return;
#ifdef _WIN32
    CloseHandle(reinterpret_cast<HANDLE>(handle_));
#else
    ::close(static_cast<int>(handle_));
#endif
    handle_ = -1;
}

}

namespace ps2::hitch {

double thread_cpu_ms() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0.0;
    const auto ticks = [](const FILETIME &t) { return static_cast<double>((static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime); };
    return (ticks(kernel) + ticks(user)) / 1e4;
#elif defined(CLOCK_THREAD_CPUTIME_ID)
    timespec time{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0) return 0.0;
    return static_cast<double>(time.tv_sec) * 1000.0 + static_cast<double>(time.tv_nsec) / 1e6;
#else
    return 0.0;
#endif
}

}  // namespace ps2::hitch
