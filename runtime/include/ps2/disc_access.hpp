#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps2::disc {
inline constexpr std::uint32_t kSector = 2048;

bool open(const std::string &path);
bool is_open();

// A prepared host read retains the admitted medium, not global guest state.
// Workers only call read, and only the owner may report/publish the result
// after checking that its mount generation is still current.
struct NativeRead {
    std::uint64_t mount{};
    std::function<void(void *)> read;
    std::function<void()> published{};
};

// Only guest-visible polls advance the journal. Prefetch and host workers
// may run earlier. Replay can defer a warm result or join a cold reader.
inline bool (*observe_read_poll)(bool ready) = nullptr;
inline bool read_ready(bool ready) {
    return observe_read_poll ? observe_read_poll(ready) : ready;
}

// Stage the whole request before calling sink. The span remains valid for
// the duration of the callback, including any nested file or sector reads.
using ByteSink = std::function<void(std::size_t offset, const std::uint8_t *data, std::size_t size)>;
void read_sectors(std::uint32_t sector, std::uint32_t count, const ByteSink &sink);

// Bounded whole-file load for module and LOADFILE consumers. A missing,
// oversized or incomplete file must never leave a partial result in out.
bool read_file(const std::string &path, std::size_t limit, std::vector<std::uint8_t> &out);
} // namespace ps2::disc
