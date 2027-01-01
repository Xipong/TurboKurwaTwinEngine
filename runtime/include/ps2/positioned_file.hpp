#pragma once

// Native retained-file I/O for the installed and optical media owners. The
// caller owns path admission, extent boundaries, publication and error policy.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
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
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ps2::positioned_file {

#ifdef _WIN32
using NativeHandle = HANDLE;
inline const NativeHandle invalid_handle = INVALID_HANDLE_VALUE;
#else
using NativeHandle = int;
inline constexpr NativeHandle invalid_handle = -1;
static_assert(sizeof(off_t) >= 8, "media requires 64-bit host file offsets");
#endif

class Handle {
public:
    Handle() = default;
    explicit Handle(NativeHandle value) : value_(value) {}
    Handle(Handle &&other) noexcept : value_(std::exchange(other.value_, invalid_handle)) {}
    Handle &operator=(Handle &&other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() {
        if (value_ == invalid_handle) return;
#ifdef _WIN32
        CloseHandle(value_);
#else
        ::close(value_);
#endif
    }
    NativeHandle get() const { return value_; }
    explicit operator bool() const { return value_ != invalid_handle; }
private:
    NativeHandle value_ = invalid_handle;
};

inline std::optional<std::uint64_t> regular_extent(const Handle &file) {
    if (!file) return {};
#ifdef _WIN32
    LARGE_INTEGER size{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileSizeEx(file.get(), &size) || size.QuadPart < 0)
        return {};
    return static_cast<std::uint64_t>(size.QuadPart);
#else
    struct stat info{};
    if (::fstat(file.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0) return {};
    return static_cast<std::uint64_t>(info.st_size);
#endif
}

enum class ReadStatus { complete, short_read, io_error, no_event, invalid_range };
enum class ReadMode { bulk_prefix, bounded_exact };
struct ReadResult {
    std::size_t bytes{};
    ReadStatus status{};
    bool complete() const { return status == ReadStatus::complete; }
};

#ifdef _WIN32
// An OVERLAPPED operation needs its own event. The call consumes the result
// before reusing the event; independent calling threads never share it.
struct ReadEvent {
    HANDLE value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~ReadEvent() { if (value) CloseHandle(value); }
};
#endif

// Windows handles must be opened for overlapped I/O. Reads use explicit
// 64-bit positions on both hosts: no shared cursor or medium-wide lock.
// A failure returns the successfully read prefix, leaving the remaining
// bytes untouched. Installed media rejects an incomplete request before
// publication; optical transfers preserve their existing zero-fill policy.
// Installed Windows reads historically reject a partial native chunk, while
// optical reads may keep fetching the remainder. Keep the existing 1 MiB
// exact component chunk policy; a bulk optical span can use one host request
// instead of chopping a large EE transfer into many tiny reads. POSIX always
// retries EINTR and continues after positive short reads.
inline ReadResult read_at(const Handle &file, std::uint64_t offset, void *target, std::size_t size,
                          ReadMode mode = ReadMode::bulk_prefix) {
    if (!size) return {0, ReadStatus::complete};
    constexpr auto max_offset = std::uint64_t(std::numeric_limits<std::int64_t>::max());
    if (!file || !target || offset > max_offset || size - 1 > max_offset - offset)
        return {0, ReadStatus::invalid_range};
#ifdef _WIN32
    thread_local const ReadEvent event;
    if (!event.value) return {0, ReadStatus::no_event};
#endif
    auto *out = static_cast<std::uint8_t *>(target);
    std::size_t done = 0;
    const auto limit = mode == ReadMode::bounded_exact ? 1u << 20 : 0x7ffff000u;
    while (done < size) {
        const auto count = std::min<std::size_t>(size - done, limit);
#ifdef _WIN32
        OVERLAPPED operation{};
        const auto at = offset + done;
        operation.Offset = static_cast<DWORD>(at);
        operation.OffsetHigh = static_cast<DWORD>(at >> 32);
        operation.hEvent = event.value;
        if (!ReadFile(file.get(), out + done, static_cast<DWORD>(count), nullptr, &operation)) {
            const auto error = GetLastError();
            if (error == ERROR_HANDLE_EOF) return {done, ReadStatus::short_read};
            if (error != ERROR_IO_PENDING) return {done, ReadStatus::io_error};
        }
        DWORD got = 0;
        if (!GetOverlappedResult(file.get(), &operation, &got, TRUE))
            return {done, GetLastError() == ERROR_HANDLE_EOF ? ReadStatus::short_read : ReadStatus::io_error};
#else
        const auto got = ::pread(file.get(), out + done, count, static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return {done, ReadStatus::io_error};
#endif
        if (!got) return {done, ReadStatus::short_read};
        done += static_cast<std::size_t>(got);
#ifdef _WIN32
        if (mode == ReadMode::bounded_exact && got != count) return {done, ReadStatus::short_read};
#endif
    }
    return {done, ReadStatus::complete};
}

} // namespace ps2::positioned_file
