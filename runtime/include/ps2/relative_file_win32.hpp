#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>

#include "ps2/positioned_file.hpp"
#include <filesystem>
#include <map>
#include <mutex>
#include <utility>
#include <vector>
#include <atomic>
#include <cstdint>
#include <limits>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ps2::installed_file {

// The fixed local NTFS counterpart of openat2(RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS).
// The root is an already admitted, pinned directory, and the caller only
// supplies a relative name from its authenticated catalog. Unlike a Win32
// absolute open this asks the I/O manager to reject reparsing in *every*
// component of that name. FILE_OPEN_REPARSE_POINT alone protects only a leaf.
//
// Microsoft contracts: OBJECT_ATTRIBUTES (OBJ_DONT_REPARSE), NtOpenFile
// (RootDirectory), NtCreateFile (relative names and sharing semantics).
// https://learn.microsoft.com/windows/win32/api/ntdef/ns-ntdef-_object_attributes
// https://learn.microsoft.com/windows/win32/api/winternl/nf-winternl-ntopenfile
class RelativeFileOpen {
public:
    using Backend = NTSTATUS (NTAPI *)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG);
    explicit RelativeFileOpen(Backend backend = function()) : backend_(backend) {}

    struct Stats {
        std::uint64_t attempts{}, opened{}, unsupported{}, rejected{};
    };

    static bool local_volume(bool unc, UINT drive_type, std::wstring_view filesystem) noexcept {
        return !unc && drive_type == DRIVE_FIXED && filesystem == L"NTFS";
    }

    // Admission runs once for the pinned mount, never on a member lookup.
    // Remote providers can accept relative opens while permitting a rename
    // outside Windows sharing rules. Keep their original absolute namespace.
    static bool admit_root(HANDLE root, std::wstring_view absolute) noexcept {
        if (!root || root == INVALID_HANDLE_VALUE || absolute.size() < 3 ||
            absolute[1] != L':' || absolute[2] != L'\\' ||
            !((absolute[0] >= L'A' && absolute[0] <= L'Z') ||
              (absolute[0] >= L'a' && absolute[0] <= L'z'))) return false;
        const wchar_t drive[]{absolute[0], L':', L'\\', L'\0'};
        const auto type = GetDriveTypeW(drive);
        if (type != DRIVE_FIXED) return false;
        wchar_t filesystem[MAX_PATH + 1]{};
        if (!GetVolumeInformationByHandleW(root, nullptr, 0, nullptr, nullptr, nullptr,
                                         filesystem, static_cast<DWORD>(std::size(filesystem)))) return false;
        return local_volume(false, type, filesystem);
    }

    // nullopt means the mount policy excludes relative lookup, or the native
    // contract is unavailable. Use the existing absolute confined traversal.
    // Missing, changed or unsafe paths are errors, never a fallback request.
    std::optional<HANDLE> open(HANDLE root, std::wstring_view relative, bool local_fixed_ntfs) const {
        if (!local_fixed_ntfs) return {};
        if (!supported_.load(std::memory_order_relaxed)) return {};
        const auto call = backend_;
        if (!call) {
            disable();
            return {};
        }
        if (!root || root == INVALID_HANDLE_VALUE || relative.empty() ||
            relative.front() == L'\\' || relative.front() == L'/' ||
            relative.find(L':') != relative.npos || relative.find(L'\0') != relative.npos ||
            relative.size() > std::numeric_limits<USHORT>::max() / sizeof(wchar_t))
            throw std::runtime_error("installed file: invalid relative open capability");
        // Catalog names are already canonical; reject dot/empty segments as
        // well so this low-level helper cannot become an escape hatch if used
        // by another caller later. This does no host I/O or allocation.
        for (auto rest = relative;;) {
            const auto slash = rest.find_first_of(L"\\/");
            const auto part = rest.substr(0, slash);
            if (part.empty() || part == L"." || part == L"..")
                throw std::runtime_error("installed file: noncanonical relative name");
            if (slash == rest.npos) break;
            rest.remove_prefix(slash + 1);
        }
        UNICODE_STRING name{};
        name.Length = name.MaximumLength = static_cast<USHORT>(relative.size() * sizeof(wchar_t));
        name.Buffer = const_cast<wchar_t *>(relative.data());
        OBJECT_ATTRIBUTES attributes{};
        attributes.Length = sizeof(attributes);
        attributes.RootDirectory = root;
        attributes.ObjectName = &name;
        // winternl.h SDKs expose the structures but do not all export these
        // documented ntdef.h/ntifs.h constants to user-mode C++ consumers.
        constexpr ULONG case_insensitive = 0x40, dont_reparse = 0x1000;
        constexpr ULONG non_directory = 0x40, open_reparse_point = 0x00200000;
        constexpr ULONG backup_intent = 0x00004000;
        attributes.Attributes = case_insensitive | dont_reparse;
        IO_STATUS_BLOCK io{};
        HANDLE file = INVALID_HANDLE_VALUE;
        attempts_.fetch_add(1, std::memory_order_relaxed);
        const auto status = call(&file, FILE_GENERIC_READ, &attributes, &io,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 non_directory | open_reparse_point | backup_intent);
        if (status == 0 && file && file != INVALID_HANDLE_VALUE) {
            opened_.fetch_add(1, std::memory_order_relaxed);
            return file;
        }
        if (file && file != INVALID_HANDLE_VALUE) CloseHandle(file);
        const auto code = static_cast<std::uint32_t>(status);
        if (code == 0xc0000002u || code == 0xc000000du ||
            code == 0xc0000010u || code == 0xc00000bbu) {
            // NOT_IMPLEMENTED / INVALID_PARAMETER / INVALID_DEVICE_REQUEST /
            // NOT_SUPPORTED. Remember provider support per mounted root.
            disable();
            return {};
        }
        rejected_.fetch_add(1, std::memory_order_relaxed);
        throw std::runtime_error("installed file: confined relative open failed (NTSTATUS " +
                                 std::to_string(code) + ")");
    }

    Stats stats() const {
        return {attempts_.load(std::memory_order_relaxed), opened_.load(std::memory_order_relaxed),
                unsupported_.load(std::memory_order_relaxed), rejected_.load(std::memory_order_relaxed)};
    }

private:
    static Backend function() {
        static const auto result = [] {
            const auto module = GetModuleHandleW(L"ntdll.dll");
            return module ? reinterpret_cast<Backend>(GetProcAddress(module, "NtOpenFile")) : nullptr;
        }();
        return result;
    }
    void disable() const {
        if (supported_.exchange(false, std::memory_order_relaxed))
            unsupported_.fetch_add(1, std::memory_order_relaxed);
    }

    const Backend backend_;
    mutable std::atomic<bool> supported_{true};
    mutable std::atomic<std::uint64_t> attempts_{}, opened_{}, unsupported_{}, rejected_{};
};

namespace fs = std::filesystem;
using positioned_file::Handle;

inline BY_HANDLE_FILE_INFORMATION checked_file_info(const Handle &handle, bool directory, bool either_kind = false) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle.get(), &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (!either_kind && bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory))
        throw std::runtime_error(directory ? "missing, unsafe or unreadable directory" : "missing, unsafe or unreadable regular file");
    return info;
}

inline Handle checked_handle(const fs::path &path, bool directory, bool *either_kind = nullptr,
                      BY_HANDLE_FILE_INFORMATION *observed = nullptr) {
    // Open the final object itself, not the target of a junction/symlink.
    // No delete sharing: a validated directory cannot be swapped out while
    // opening a descendant by name. Keep these handles until admission ends.
    // FILE_LIST_DIRECTORY makes the directory handle participate in Win32
    // sharing checks; FILE_READ_ATTRIBUTES alone does not pin its name.
    const DWORD access = directory ? FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES : GENERIC_READ;
    const DWORD sharing = directory ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE;
    const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS |
                        (directory ? 0 : FILE_FLAG_OVERLAPPED);
    Handle handle(CreateFileW(path.c_str(), access, sharing, nullptr, OPEN_EXISTING, flags, nullptr));
    if (!handle || GetFileType(handle.get()) != FILE_TYPE_DISK)
        throw std::runtime_error(directory ? "missing, unsafe or unreadable directory" : "missing, unsafe or unreadable regular file");
    const auto info = checked_file_info(handle, directory, either_kind != nullptr);
    if (either_kind) *either_kind = bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    if (observed) *observed = info;
    return handle;
}

// Supply already admitted relative names and use one Admission per root.
// The caller chooses how many distinct parent directories to keep pinned.
class PinnedRoot {
public:
    class Admission {
        friend class PinnedRoot;
    public:
        explicit Admission(std::size_t pin_limit) : pin_limit_(pin_limit) {}
    private:
        bool can_pin() const { return directories.size() < pin_limit_; }
        // A pinned parent needs only the directory/reparse attributes, not
        // a second file-ID/size/timestamp query. Some UNC providers do not
        // implement the narrow query; remember that and use the exact
        // existing full metadata check instead.
        void check_directory(const Handle &pinned) {
            if (attribute_query.load(std::memory_order_relaxed)) {
                FILE_ATTRIBUTE_TAG_INFO info{};
                if (GetFileInformationByHandleEx(pinned.get(),FileAttributeTagInfo,&info,sizeof info)) {
                    if (!(info.FileAttributes&FILE_ATTRIBUTE_DIRECTORY) ||
                        (info.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))
                        throw std::runtime_error("missing, unsafe or unreadable directory");
                    return;
                }
                const auto error=GetLastError();
                if (error==ERROR_INVALID_FUNCTION || error==ERROR_NOT_SUPPORTED ||
                    error==ERROR_INVALID_PARAMETER || error==ERROR_CALL_NOT_IMPLEMENTED)
                    attribute_query.store(false,std::memory_order_relaxed);
            }
            checked_file_info(pinned,true);
        }
        const std::size_t pin_limit_;
        std::atomic<bool> attribute_query{true};
        std::mutex mutex;
        std::map<fs::path, Handle> directories;
    };

    explicit PinnedRoot(const fs::path &root) {
        const auto name = fs::absolute(root).lexically_normal().make_preferred().native();
        std::size_t end;
        // A drive or UNC share is the trusted volume boundary, not a normal
        // directory. Walk and pin every descendant from there. The extended
        // path spelling avoids Win32 aliasing of trailing dots/spaces.
        if (name.size() >= 3 && name[1] == L':' && name[2] == L'\\') {
            end = 3;
            path_ = L"\\\\?\\" + name.substr(0, end);
        } else if (name.starts_with(L"\\\\")) {
            const auto server = name.find(L'\\', 2);
            if (server == std::wstring::npos || server == 2 || name[2] == L'.' || name[2] == L'?')
                throw std::runtime_error("invalid UNC root path");
            end = name.find(L'\\', server + 1);
            if (end == std::wstring::npos) end = name.size();
            if (end == server + 1) throw std::runtime_error("missing UNC share");
            path_ = L"\\\\?\\UNC\\" + name.substr(2, end - 2) + L"\\";
        } else {
            throw std::runtime_error("root path has no drive or UNC share");
        }
        for (const auto &part : fs::path(name.substr(end)).relative_path()) {
            if (part.empty()) continue;
            path_ /= part;
            held_.push_back(checked_handle(path_, true));
        }
        if (!held_.empty()) relative_allowed_ = RelativeFileOpen::admit_root(held_.back().get(), name);
    }

    bool is_unc() const { return path_.native().starts_with(L"\\\\?\\UNC\\"); }
    RelativeFileOpen::Stats relative_stats() const { return relative_.stats(); }

    // The catalog compiles the UTF-16 relative spelling once. The native
    // opener performs one confined lookup from the admitted root, removing
    // repeated parent-path construction and per-parent attribute RPCs. The
    // existing absolute traversal remains mandatory for UNC, remote/mapped
    // drives and unrecognized volumes, and for unsupported local providers.
    Handle catalog_file(const fs::path &name, Admission &admission,
                        BY_HANDLE_FILE_INFORMATION &observed) const {
        if (!held_.empty()) {
            if (const auto raw = relative_.open(held_.back().get(), name.native(), relative_allowed_)) {
                Handle file(*raw);
                if (GetFileType(file.get()) != FILE_TYPE_DISK)
                    throw std::runtime_error("missing, unsafe or unreadable regular file");
                observed = checked_file_info(file, false);
                return file;
            }
        }
        return file(name, nullptr, &admission, &observed);
    }

    Handle file(const fs::path &name, bool *either_kind = nullptr, Admission *admission = nullptr,
                BY_HANDLE_FILE_INFORMATION *observed = nullptr) const {
        if (name.empty() || name.has_root_path() || name.native().find_first_of(L":\0", 0, 2) != std::wstring::npos)
            throw std::runtime_error("invalid relative filename");
        std::vector<Handle> directories;
        auto path = path_;
        for (const auto &part : name.parent_path()) {
            if (part == L"..") throw std::runtime_error("invalid relative parent");
            path /= part;
            if (admission) {
                const Handle *pinned = nullptr;
                bool room;
                {
                    const std::lock_guard lock(admission->mutex);
                    const auto found = admission->directories.find(path);
                    if (found != admission->directories.end()) pinned = &found->second;
                    room = admission->can_pin();
                }
                if (pinned) {
                    // Never erased during the owner's lifetime. The handle pins
                    // the name; every traversal still checks its attributes.
                    admission->check_directory(*pinned);
                    continue;
                }
                if (room) {
                    // Opening a parent on a network share may block. Keep the
                    // map lock out of that I/O, including simultaneous misses.
                    auto opened = checked_handle(path, true);
                    {
                        const std::lock_guard lock(admission->mutex);
                        if (admission->can_pin()) {
                            admission->directories.try_emplace(path, std::move(opened));
                            continue;
                        }
                    }
                    directories.push_back(std::move(opened));
                    continue;
                }
            }
            directories.push_back(checked_handle(path, true));
        }
        return checked_handle(path / name.filename(), false, either_kind, observed);
    }
private:
    fs::path path_;
    std::vector<Handle> held_;
    bool relative_allowed_{};
    RelativeFileOpen relative_;
};

} // namespace ps2::installed_file
#endif