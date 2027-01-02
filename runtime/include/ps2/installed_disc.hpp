#pragma once

#include "ps2/disc_access.hpp"
#include "ps2/native_file.hpp"

#include <array>
#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <string_view>

namespace ps2::disc {
template<class T>
bool read_ready(const std::future<T> &result) {
    return read_ready(result.wait_for(std::chrono::seconds::zero()) == std::future_status::ready);
}

using Entry = ::ps2::NativeFileInfo;
using AssetBytes = std::shared_ptr<const std::vector<std::uint8_t>>;

std::uint64_t mount_revision();
std::optional<Entry> find(const std::string &path);
using ::ps2::NativeFile;
NativeFile open_native_file(const std::string &name);
// Return the installed index's declared identity for a current component.
// This does not authenticate the payload; install/import verification owns that.
std::optional<std::array<std::uint8_t,32>> component_declared_sha256(const Entry &file);
// Render/IOP owner prepares an exact worker read against the held mounted
// layout. The worker only calls read; the owner checks mount before publishing.
NativeRead prepare_sector_read(std::uint32_t sector, std::uint32_t count);
bool native_read_current(std::uint64_t mount);
// Publish from the retained file after checking its mount generation. A zero
// generation denotes an unmounted source, such as rom0:ROMVER.
void read_native_file(const NativeFile &file, std::uint64_t offset, void *out, std::size_t size);
void read_native_file(const NativeFile &file, std::uint64_t offset, std::size_t size, const ByteSink &sink);

void report_archive_stats();
AssetBytes named_resource(std::string_view name, std::size_t limit);
// Open a movie from the authenticated catalog.
NativeFile open_native_movie(const std::string &name);
// Read relative to one bounded stream member of the mounted source.
NativeFile open_native_stream_member(std::uint32_t member);
// Optional background reads retain the current installation, never a later
// mount. Only the owner calls this factory; the worker uses the returned bank.
using StreamBank = std::function<NativeFile(std::uint32_t)>;
StreamBank prepare_stream_bank();
// Archive ordinals are stable across raw and split installs of the admitted
// retail layout. Work owns the mount while the caller owns publication.
struct ArchiveMember { std::uint32_t ordinal, bytes; };
struct ArchiveRead {
    std::uint64_t mount{};
    std::function<AssetBytes()> read;
};
std::optional<ArchiveMember> archive_member(std::string_view name);
ArchiveRead prepare_archive_read(ArchiveMember member);
std::function<void()> prepare_archive_warm(ArchiveMember member);
// The CRI device-control ABI may request the original location as metadata.
std::optional<std::uint32_t> native_movie_sector(const std::string &name);

// Bound IOMAN source. FileCursor owns offsets, EOF and guest publication.
struct InstalledFile {
    disc::NativeFile file;

    bool bind(const std::string &path, std::uint32_t &size) {
        file = disc::open_native_file(path);
        if (!file.read || file.size > UINT32_MAX) return false;
        size = static_cast<std::uint32_t>(file.size);
        return true;
    }

    void read(std::uint64_t offset, void *out, std::size_t n) const {
        disc::read_native_file(file, offset, out, n);
    }
};

} // namespace ps2::disc
