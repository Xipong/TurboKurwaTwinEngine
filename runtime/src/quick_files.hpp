#pragma once
#include "ps2/os.hpp"
#include <charconv>
#include <compare>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>

namespace ps2::quick {

enum class SaveResult { saved, failed, busy };
// F5 uses the state card. Power-on and F8 record their own current card.
enum class CardAt { own, state, none };

// Optional localized player messages supplied by the host. Notices can
// survive the frame that issued them, so use static strings.
struct QuickMessages {
    std::string_view saving, loading, saved, save_failed, writer_busy, write_pending, no_folder;
    std::string_view load_pending, no_save, read_failed, load_failed, rolled_back, halted;
    std::string_view loaded, card_unchanged, timed_out;
};

inline std::string frame_text(std::uint64_t frame) {
    char text[32];
    std::snprintf(text, sizeof text, "f%06llu", static_cast<unsigned long long>(frame));
    return text;
}

inline std::filesystem::path with_suffix(std::filesystem::path p, const char *suffix) {
    p += suffix;
    return p;
}

// ---- files ----

// The finished file appears in one step (os::replace_file in ps2/os.hpp): the bytes go to "<file>.tmp", are forced to the disk, and
// the finished file then replaces the target, with a few retries when a virus scanner holds it for a moment. A reader (F8, another
// program) never sees half a file, and a crash in the middle leaves no broken state behind.
inline bool write_whole(const std::filesystem::path &target, const void *data, std::size_t size, std::string &why) {
    return os::replace_file(os::utf8(target), data, size, &why);
}

template<class Buffer> bool read_whole(const std::filesystem::path &file, Buffer &out, std::size_t extra = 0) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    const std::streamoff size = in.tellg();
    if (size < 0 || extra > out.max_size() || static_cast<std::uintmax_t>(size) > out.max_size() - extra ||
        size > std::numeric_limits<std::streamsize>::max() || !in.seekg(0)) return false;
    if (extra) out.reserve(static_cast<std::size_t>(size) + extra);
    out.resize(static_cast<std::size_t>(size));
    if (size && !in.read(reinterpret_cast<char *>(out.data()), size)) return false;
    return in.peek() == std::char_traits<char>::eof() && !in.bad();
}

inline std::string megabytes(std::size_t bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MB", static_cast<double>(bytes) / 1048576.0);
    return text;
}

// Coarse filesystems can give several saves exactly the same write time.
// Order collisions by publication number, not by the spelling of "_10" or
// by a frame counter that can go backwards after F8. Legacy unsuffixed files
// within a second still sort by frame.
struct QuickName {
    std::string group;
    std::uint64_t sequence = 1, frame = 0;
    auto operator<=>(const QuickName &) const = default;
};

inline QuickName quick_name(std::string_view stem) {
    const auto number = [](std::string_view digits, std::uint64_t &value) {
        const auto end = digits.data() + digits.size();
        const auto result = std::from_chars(digits.data(), end, value);
        return result.ec == std::errc{} && result.ptr == end;
    };
    QuickName key;
    std::uint64_t n{};
    const auto suffix = stem.rfind('_');
    if (suffix != stem.npos && number(stem.substr(suffix + 1), n) && n >= 2) {
        key.sequence = n;
        stem = stem.substr(0, suffix);
    }
    const auto frame = stem.rfind("_f");
    if (frame != stem.npos && number(stem.substr(frame + 2), n)) {
        key.frame = n;
        stem = stem.substr(0, frame);
    }
    key.group = stem;
    return key;
}

inline std::string unique_name(const std::filesystem::path &dir, const std::string &name) {
    namespace fs = std::filesystem;
    const auto wanted = quick_name(name);
    std::uint64_t last = 0;
    std::error_code error;
    // Never fill holes left by pruning: a recycled base name sorts first.
    // Reserve names even for directories and orphaned recording/card copies.
    for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
        const auto file = os::utf8(it->path().filename());
        if (!file.starts_with(wanted.group)) continue;
        const auto ext = file.find(".state");
        if (ext == file.npos || (ext + 6 < file.size() && file[ext + 6] != '.')) continue;
        const auto key = quick_name(std::string_view(file).substr(0, ext));
        if (key.group == wanted.group && key.sequence > last) last = key.sequence;
    }
    if (error || last == UINT64_MAX) return {};
    const auto candidate = last ? name + "_" + std::to_string(last + 1) : name;
    // The host may also match a differently cased path. Fail closed if its
    // absence cannot be established, including a dangling link.
    const auto status = fs::symlink_status(dir / (candidate + ".state"), error);
    return status.type() == fs::file_type::not_found ? candidate : std::string{};
}

} // namespace ps2::quick
