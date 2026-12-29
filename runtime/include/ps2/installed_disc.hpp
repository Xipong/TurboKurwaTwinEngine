#pragma once

#include "ps2/disc_access.hpp"
#include "ps2/native_file.hpp"

#include <array>
#include <chrono>
#include <future>
#include <memory>
#include <optional>

namespace ps2::disc {
// Only the emulation thread samples these promise futures. Recording captures
// the decision, replay may defer a warm result or join a cold one at that poll.
inline bool (*observe_read_poll)(bool ready) = nullptr;
inline bool read_ready(bool ready) {
    return observe_read_poll ? observe_read_poll(ready) : ready;
}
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
struct NativeRead {
    std::uint64_t mount{};
    std::function<void(void *)> read;
};
NativeRead prepare_sector_read(std::uint32_t sector, std::uint32_t count);
bool native_read_current(std::uint64_t mount);
// Publish from the retained file after checking its mount generation. A zero
// generation denotes an unmounted source, such as rom0:ROMVER.
void read_native_file(const NativeFile &file, std::uint64_t offset, void *out, std::size_t size);
void read_native_file(const NativeFile &file, std::uint64_t offset, std::size_t size, const ByteSink &sink);
} // namespace ps2::disc
