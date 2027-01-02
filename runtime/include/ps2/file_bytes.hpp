#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>

namespace ps2 {
enum class FileRead { ok, open, bounds, changed };
struct FileBounds {
    std::size_t minimum, maximum;
    std::size_t extra_capacity = 0;
};

// Read one ordinary host file, not a mounted member. Size and bytes come
// from the same open stream. Only consume the destination on success.
// The final EOF check catches growth, not in-place edits of the same size.
namespace file_detail {
inline FileRead read(const std::filesystem::path &path, FileBounds bounds, auto prepare) {
    std::ifstream in;
#ifdef _WIN32
    // Avoid small refills on network shares for large sequential packages.
    if (bounds.maximum >= (1u << 20)) in.rdbuf()->pubsetbuf(nullptr, 256 * 1024);
#endif
    in.open(path, std::ios::binary | std::ios::ate);
    if (!in) return FileRead::open;
    const std::streamoff size = in.tellg();
    if (size < 0 || size > std::numeric_limits<std::streamsize>::max() ||
        std::uintmax_t(size) < bounds.minimum || std::uintmax_t(size) > bounds.maximum)
        return FileRead::bounds;
    if (!in.seekg(0)) return FileRead::changed;
    auto *data = prepare(static_cast<std::size_t>(size));
    if (size && !in.read(reinterpret_cast<char *>(data), size)) return FileRead::changed;
    if (in.peek() != std::char_traits<char>::eof() || in.bad()) return FileRead::changed;
    return FileRead::ok;
}
} // namespace file_detail

inline FileRead read_file_bytes(const std::filesystem::path &path, auto &out, FileBounds bounds) {
    static_assert(sizeof(*out.data()) == 1);
    if (bounds.extra_capacity > out.max_size()) return FileRead::bounds;
    const auto limit = out.max_size() - bounds.extra_capacity;
    if (bounds.maximum > limit) bounds.maximum = limit;
    return file_detail::read(path, bounds, [&](std::size_t size) {
        if (bounds.extra_capacity) out.reserve(size + bounds.extra_capacity);
        out.resize(size);
        return out.data();
    });
}

inline FileRead read_file_bytes(const std::filesystem::path &path, std::span<std::uint8_t> out) {
    return file_detail::read(path, {out.size(), out.size()}, [&](std::size_t) { return out.data(); });
}
} // namespace ps2
