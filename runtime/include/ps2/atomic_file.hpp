#pragma once

// Shared by standalone host tools and the runtime. Only users of this header
// need platform headers; ps2/os.hpp remains free of windows.h.
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace ps2::os {
namespace file_detail {
namespace fs = std::filesystem;

// Trust the drive/share root, not existing ancestors of a missing file.
inline bool unlinked_path(fs::path at) {
    if (!at.is_absolute()) return false;
    auto root = at.root_path();
#ifdef _WIN32
    if (at.root_name().native().starts_with(L"\\\\")) {
        const auto tail = at.relative_path();
        if (tail.empty()) return false;
        root /= *tail.begin();
    }
#endif
    if (!at.has_filename()) at = at.parent_path();
    while (!at.empty() && at != root) {
#ifdef _WIN32
        const DWORD attrs = GetFileAttributesW(at.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) return false;
        } else {
            const DWORD code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) return false;
        }
#else
        std::error_code error;
        const auto status = fs::symlink_status(at, error);
        if (fs::is_symlink(status) || (error && error != std::errc::no_such_file_or_directory)) return false;
#endif
        auto parent = at.parent_path();
        if (parent == at) return false;
        at = std::move(parent);
    }
    return true;
}

// The caller chooses how to publish: replace an edited file, or install a
// first image without overwriting a concurrent winner. Never reuse a .tmp.
class StagedFile {
    fs::path name_;
    bool owned_ = false;
public:
    StagedFile(const fs::path &target, const char *suffix) : name_(target) { name_ += suffix; }
    StagedFile(const StagedFile &) = delete;
    StagedFile &operator=(const StagedFile &) = delete;
    ~StagedFile() { discard(); }
    void discard() {
        std::error_code ignored;
        if (owned_) {
            fs::remove(name_, ignored);
            owned_ = false;
        }
    }
    const fs::path &name() const { return name_; }
    void moved() { owned_ = false; }
    void write(const void *data, std::size_t size) {
#ifdef _WIN32
        if (size > MAXDWORD) throw std::runtime_error("file too large");
        name_ += std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId())
               + L"-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count());
        const HANDLE file = CreateFileW(name_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) throw std::system_error(GetLastError(), std::system_category(), "cannot create staging file");
        owned_ = true;
        DWORD count = 0;
        const bool synced = (!size || (WriteFile(file, data, DWORD(size), &count, nullptr) && count == size)) && FlushFileBuffers(file);
        const bool closed = CloseHandle(file) != 0;
#else
        auto pattern = name_.native() + "XXXXXX";
        const int fd = ::mkstemp(pattern.data());
        if (fd < 0) throw std::system_error(errno, std::generic_category(), "cannot create staging file");
        name_ = std::move(pattern);
        owned_ = true;
        auto next = static_cast<const char *>(data);
        unsigned interruptions = 0;
        while (size) {
            const auto count = ::write(fd, next, size);
            if (count < 0 && errno == EINTR && interruptions++ < 16) continue;
            if (count <= 0) break;
            next += count;
            size -= static_cast<std::size_t>(count);
            interruptions = 0;
        }
        const bool synced = !size && ::fsync(fd) == 0;
        const bool closed = ::close(fd) == 0;
#endif
        if (!synced || !closed) throw std::runtime_error("cannot flush staging file");
    }
};

#ifndef _WIN32
inline void sync_folder(const fs::path &folder) {
    const int fd = ::open(folder.empty() ? "." : folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
}
#endif

inline std::error_code move_replacing(const fs::path &from, const fs::path &to) {
#ifdef _WIN32
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return {static_cast<int>(GetLastError()), std::system_category()};
    return {};
#else
    const auto folder = to.parent_path();
    std::error_code error;
    fs::rename(from, to, error);
    if (!error) sync_folder(folder);
    return error;
#endif
}
} // namespace file_detail

inline void require_unlinked_path(const std::filesystem::path &target) {
    if (!target.is_absolute()) throw std::runtime_error("reparse guard requires an absolute path");
    if (!file_detail::unlinked_path(target)) throw std::runtime_error("user-data may not traverse symlinks/junctions");
}

struct SettingsWrite {
    bool create_parents = false;
    unsigned attempts = 1;
};

// Verify may throw the caller's distinct conflict exception. Check again
// after every wait; the final check and atomic rename are not a single CAS.
template<class Verify>
void replace_settings_file(const std::filesystem::path &target, std::string_view bytes,
                           Verify verify, SettingsWrite options = {}) {
    require_unlinked_path(target);
    if (std::filesystem::is_directory(target)) throw std::runtime_error("settings destination is a directory");
    if (options.create_parents) {
        std::filesystem::create_directories(target.parent_path());
        require_unlinked_path(target);
    }
    file_detail::StagedFile temp(target, ".new-");
    temp.write(bytes.data(), bytes.size());
    for (unsigned attempt = 0; attempt < options.attempts; ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        require_unlinked_path(target);
        require_unlinked_path(temp.name());
        verify();
        if (!file_detail::move_replacing(temp.name(), target)) {
            temp.moved();
            return;
        }
    }
    throw std::runtime_error("cannot replace settings file");
}
} // namespace ps2::os
