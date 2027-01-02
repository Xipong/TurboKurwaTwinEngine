#pragma once

#include "ps2/installed_file_source.hpp"
#include "ps2/positioned_file.hpp"
#include "ps2/relative_file_win32.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>

#if defined(_WIN32) || defined(__linux__)
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#if __has_include(<linux/openat2.h>)
#include <linux/openat2.h>
#endif
#include <unistd.h>
#endif

namespace ps2::installed_file {

#ifdef __linux__
namespace fs = std::filesystem;
using positioned_file::Handle;
using positioned_file::NativeHandle;

inline Handle directory_at(NativeHandle parent, const fs::path &name) {
    Handle directory(openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!directory) throw std::runtime_error("missing, unsafe or unreadable directory");
    return directory;
}

class PinnedRoot {
public:
    struct Admission { explicit Admission(std::size_t) {} };
    bool is_unc() const { return false; }

    explicit PinnedRoot(const fs::path &root) : root_(directory_at(AT_FDCWD, "/")) {
        for (const auto &part : fs::absolute(root).relative_path()) {
            if (part.empty() || part == ".") continue;
            root_ = directory_at(root_.get(), part);
        }
    }

    Handle file(const fs::path &name, bool *either_kind = nullptr, Admission * = nullptr) const {
        // The openat fallback must enforce the same confinement as openat2.
        if (name.empty() || name.has_root_path() || name.native().find('\0') != std::string::npos)
            throw std::runtime_error("invalid relative filename");
        for (const auto &part : name)
            if (part == "..") throw std::runtime_error("invalid relative parent");
        auto handle = open_leaf(name);
        if (!handle) throw std::runtime_error("missing, unsafe or unreadable regular file");
        if (either_kind) {
            struct stat info{};
            if (fstat(handle.get(), &info) || !(S_ISREG(info.st_mode) || S_ISDIR(info.st_mode))) throw std::runtime_error("invalid stream backing");
            *either_kind = S_ISDIR(info.st_mode);
        }
        return handle;
    }
    // Member names are terminated strings in the authenticated catalog. Feed
    // them straight to the same confined lookup on every live validation.
    Handle catalog_file(const char *name) const {
        if (auto result = open_beneath(name)) return std::move(*result);
        return file(fs::path(name));
    }
private:
    static constexpr int leaf_flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
    std::optional<Handle> open_beneath(const char *name) const {
#if defined(SYS_openat2) && defined(RESOLVE_NO_SYMLINKS)
        static thread_local bool supported = true;
        if (supported) {
            constexpr open_how how{leaf_flags, 0, RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS};
            const int fd = static_cast<int>(::syscall(SYS_openat2, root_.get(), name, &how, sizeof(how)));
            if (fd >= 0) return Handle(fd);
            if (errno != ENOSYS && errno != EPERM) throw std::runtime_error("missing or unsafe installed path");
            supported = false;
        }
#endif
        return std::nullopt;
    }
    Handle open_leaf(const fs::path &name) const {
        if (name.has_parent_path()) {
            if (auto result = open_beneath(name.c_str())) return std::move(*result);
        }
        auto directory = root_.get();
        Handle child;
        for (const auto &part : name.parent_path()) {
            child = directory_at(directory, part);
            directory = child.get();
        }
        return Handle(openat(directory, name.filename().c_str(), leaf_flags));
    }
    Handle root_;
};
#endif

inline std::uint64_t file_size(const Handle &file) {
    const auto size = positioned_file::regular_extent(file);
#ifdef _WIN32
    if (!size) throw std::runtime_error("cannot determine file size");
#else
    if (!size) throw std::runtime_error("not a readable regular file");
#endif
    return *size;
}

inline void read_file(const Handle &file, std::uint64_t offset, char *out, std::size_t size) {
    const auto result = positioned_file::read_at(file, offset, out, size, positioned_file::ReadMode::bounded_exact);
    if (result.status == positioned_file::ReadStatus::no_event)
        throw std::runtime_error("cannot allocate component read event");
    if (!result.complete()) throw std::runtime_error("short component read");
}

#ifdef _WIN32
inline Identity file_identity(const BY_HANDLE_FILE_INFORMATION &info) {
    auto pair = [](DWORD hi, DWORD lo) { return (std::uint64_t(hi) << 32) | lo; };
    return {pair(info.nFileSizeHigh, info.nFileSizeLow), info.dwVolumeSerialNumber,
            pair(info.nFileIndexHigh, info.nFileIndexLow),
            pair(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime), 0};
}
#endif

inline Identity inspect(const Handle &file) {
#ifdef _WIN32
    return file_identity(checked_file_info(file, false));
#else
    struct stat s{};
    if (fstat(file.get(), &s) || !S_ISREG(s.st_mode) || s.st_size < 0) throw std::runtime_error("invalid installed member");
    auto stamp = [](timespec t) { return std::uint64_t(t.tv_sec)*1000000000u + t.tv_nsec; };
    return {std::uint64_t(s.st_size), s.st_dev, s.st_ino, stamp(s.st_mtim), stamp(s.st_ctim)};
#endif
}

// A directory acquired as an either-kind leaf stays pinned during admission.
inline Handle open_child(const PinnedRoot &root, const fs::path &directory, const Handle &held,
                         std::string_view leaf, PinnedRoot::Admission &admission) {
    if (leaf.empty() || leaf == "." || leaf == ".." || leaf.find_first_of("/\\:\0", 0, 4) != leaf.npos)
        throw std::runtime_error("invalid installed child name");
#ifdef _WIN32
    (void)held; // prevents rename during the absolute traversal
    return root.file(directory / fs::path(leaf), nullptr, &admission);
#else
    (void)root; (void)directory; (void)admission;
    Handle file(openat(held.get(), std::string(leaf).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!file) throw std::runtime_error("missing or unsafe installed child");
    return file;
#endif
}

// Admission walks the complete path and retains directory pins. Live requests
// use compiled names and the same pins, even if the mount has been retired.
class CatalogRoot {
public:
    CatalogRoot(const fs::path &path, std::size_t pins)
        : root_(std::make_shared<PinnedRoot>(path)), directories_(std::make_shared<PinnedRoot::Admission>(pins)) {}

    Handle operator()(const char *name, Identity &identity) const {
#ifdef _WIN32
        BY_HANDLE_FILE_INFORMATION observed{};
        auto file = root_->file(fs::path(name), nullptr, directories_.get(), &observed);
        identity = file_identity(observed);
#else
        auto file = root_->catalog_file(name);
        identity = inspect(file);
#endif
        return file;
    }

    // The catalog owns the NUL-terminated spelling for the source lifetime.
    Source<Handle>::Open prepare(const char *name) const {
#ifdef _WIN32
        return [root = root_, directories = directories_, path = fs::path(name).make_preferred()](Identity &id) {
            BY_HANDLE_FILE_INFORMATION observed{};
            auto file = root->catalog_file(path, *directories, observed);
            id = file_identity(observed);
            return file;
        };
#else
        return [root = root_, name](Identity &id) {
            auto file = root->catalog_file(name);
            id = inspect(file);
            return file;
        };
#endif
    }
#ifdef _WIN32
    auto relative_stats() const { return root_->relative_stats(); }
#endif
private:
    std::shared_ptr<PinnedRoot> root_;
    std::shared_ptr<PinnedRoot::Admission> directories_;
};

} // namespace ps2::installed_file
#endif
