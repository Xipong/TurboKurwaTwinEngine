#pragma once

#include "ps2/installed_root.hpp"
#include "ps2/ordered_admission.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ps2::installed_file {

struct LayoutLimits {
    std::uint64_t logical_bytes;
    std::size_t extents, segment_bytes, segments;
};

// A contiguous extent manifest with strict LF/TSV framing. Names and
// declared digests borrow the index until admission finishes. No field in
// this format is proof of payload or manifest identity.
struct Extent {
    std::uint64_t start, size;
    std::string_view name, sha;
};

namespace manifest {
inline std::string_view line(std::string_view &text) {
    const auto end = text.find('\n');
    if (end == std::string_view::npos) throw std::runtime_error("missing LF terminator");
    const auto row = text.substr(0, end);
    text.remove_prefix(end + 1);
    return row;
}

template<std::size_t N>
inline std::array<std::string_view, N> fields(std::string_view row) {
    std::array<std::string_view, N> result{};
    for (std::size_t i = 0; i < N; ++i) {
        const auto tab = row.find('\t');
        if ((tab == std::string_view::npos) != (i == N - 1)) throw std::runtime_error("wrong field count");
        result[i] = row.substr(0, tab);
        if (tab != std::string_view::npos) row.remove_prefix(tab + 1);
    }
    return result;
}

inline std::uint64_t decimal(std::string_view field) {
    if (field.empty() || field.size() > 11 || (field.size() > 1 && field.front() == '0'))
        throw std::runtime_error("invalid byte offset or size");
    std::uint64_t number = 0;
    const auto end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end) throw std::runtime_error("invalid byte offset or size");
    return number;
}

inline void check_sha(std::string_view field) {
    if (field.size() != 64 || field.find_first_not_of("0123456789abcdef") != std::string_view::npos)
        throw std::runtime_error("invalid SHA-256 field");
}

inline std::string path_key(std::string_view name, LayoutLimits limits) {
    std::string key(name);
    for (char &c : key) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    constexpr std::string_view first = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    constexpr std::string_view all = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
    std::size_t segments = 0;
    for (std::string_view left = key;;) {
        const auto slash = left.find('/');
        const auto part = left.substr(0, slash);
        if (++segments > limits.segments || part.empty() || part.size() > limits.segment_bytes ||
            first.find(part.front()) == std::string_view::npos || part.back() == '.' ||
            part.find_first_not_of(all) != std::string_view::npos)
            throw std::runtime_error("invalid component path");
        const auto stem = part.substr(0, part.find('.'));
        if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
            (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
             stem.back() >= '1' && stem.back() <= '9'))
            throw std::runtime_error("reserved component path");
        if (slash == std::string_view::npos) return key;
        left.remove_prefix(slash + 1);
    }
}
} // namespace manifest

inline std::vector<Extent> parse_layout(std::string_view text, std::string_view magic,
                                        std::uint32_t sector_bytes, LayoutLimits limits) {
    using namespace manifest;
    if (line(text) != magic) throw std::runtime_error("unknown layout header");
    const auto [logical, digest] = fields<2>(line(text));
    const auto source_bytes = decimal(logical);
    check_sha(digest);
    if (!sector_bytes || !source_bytes || source_bytes > limits.logical_bytes || source_bytes % sector_bytes)
        throw std::runtime_error("logical disc size outside limits");

    // Validate the complete index before opening component files. Store
    // views into bounded index storage, and fold only ASCII for collisions.
    std::vector<Extent> rows;
    std::vector<std::string> keys;
    std::uint64_t end = 0;
    while (!text.empty()) {
        if (rows.size() == limits.extents) throw std::runtime_error("too many layout extents");
        const auto [offset, length, sha, name] = fields<4>(line(text));
        const auto size = decimal(length);
        if (decimal(offset) != end || !size || size > source_bytes - end)
            throw std::runtime_error("unordered, noncontiguous or out-of-bounds extent");
        check_sha(sha);
        rows.push_back({end, size, name, sha});
        keys.push_back(path_key(name, limits));
        end += size;
    }
    if (end != source_bytes) throw std::runtime_error("extents do not cover logical disc");
    struct Node { std::string_view spelling; bool directory; };
    std::map<std::string_view, Node> nodes;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto &row = rows[i];
        const std::string_view key = keys[i];
        auto slash = key.find('/');
        for (;;) {
            const bool directory = slash != std::string::npos;
            const auto name = row.name.substr(0, slash);
            const auto [it, inserted] = nodes.emplace(key.substr(0, slash), Node{name, directory});
            if (!inserted && (!directory || !it->second.directory || it->second.spelling != name))
                throw std::runtime_error("duplicate, case-colliding or aliasing component path");
            if (!directory) break;
            slash = key.find('/', slash + 1);
        }
    }
    return rows;
}

#if defined(_WIN32) || defined(__linux__)
// Only retained files and immutable snapshots enter the sector map. Special
// rows may build other banks without publishing their original disc ranges.
struct Component {
    std::uint64_t start, size;
    std::string name;
    std::array<std::uint8_t, 32> declared_sha256{};
    Handle handle;
    std::shared_ptr<const std::vector<std::uint8_t>> snapshot;
    std::vector<char> last_sector;

    explicit Component(const Extent &row) : start(row.start), size(row.size), name(row.name) {
        // parse_layout has already checked the spelling and length.
        if (row.sha.size() != 64) throw std::runtime_error("invalid digest length");
        const auto nibble = [](char c) { return c <= '9' ? c-'0' : c-'a'+10; };
        for (std::size_t n = 0; n < declared_sha256.size(); ++n)
            declared_sha256[n] = static_cast<std::uint8_t>((nibble(row.sha[n*2])<<4) | nibble(row.sha[n*2+1]));
    }

    void read(std::uint64_t at, void *out, std::size_t bytes) const {
        if (at > size || bytes > size - at || (bytes && !out))
            throw std::runtime_error("read outside named component");
        if (!bytes) return;
        if (handle) read_file(handle, at, static_cast<char *>(out), bytes);
        else if (snapshot && snapshot->size() == size) std::memcpy(out, snapshot->data() + at, bytes);
        else throw std::runtime_error("missing component backing");
    }
};

template<std::uint32_t SectorBytes>
class Components {
    static_assert(SectorBytes > 0);
public:
    // The adapter specifies padding, serial barriers, backing selection and
    // guest spelling. Never parallelize across a special row or a gap.
    static Components admit(const std::vector<Extent> &rows, std::size_t lanes, const auto &padding,
                            const auto &barrier, const auto &open, const auto &guest_name) {
        Components result;
        auto &files = result.files_;
        files.reserve(rows.size());
        const auto load = [&](std::size_t i) {
            const auto &row = rows[i];
            Component file(row);
            const auto end = row.start + row.size;
            const auto tail = (SectorBytes - end % SectorBytes) % SectorBytes;
            if (tail && i + 1 < rows.size() && padding(rows[i + 1])) {
                if (tail > rows[i + 1].size) throw std::runtime_error("invalid last sector");
                file.last_sector.resize(tail);
            }
            try {
                open(row, file, file.last_sector.empty() ? std::string_view{} : rows[i + 1].name);
                if ((file.handle && file_size(file.handle) != row.size) ||
                    (file.snapshot && file.snapshot->size() != row.size))
                    throw std::runtime_error("component file size mismatch");
            } catch (const std::exception &error) {
                throw std::runtime_error(file.name + ": " + error.what());
            }
            return file;
        };
        for (std::size_t i = 0; i < rows.size();) {
            if (padding(rows[i])) { ++i; continue; }
            if (lanes > 1 && !barrier(rows[i])) {
                auto last = i + 1;
                while (last < rows.size() && !padding(rows[last]) && !barrier(rows[last])) ++last;
                auto admitted = ordered_admission(last - i, lanes, [&](std::size_t n) { return load(i + n); });
                for (auto &file : admitted) files.push_back(std::move(file));
                i = last;
            } else {
                auto file = load(i++);
                if (file.handle || file.snapshot) files.push_back(std::move(file));
            }
        }
        auto &index = result.by_name_;
        index.reserve(files.size());
        for (auto &file : files) {
            if ((!file.handle && !file.snapshot) || file.start % SectorBytes ||
                file.start / SectorBytes > UINT32_MAX || file.size > UINT32_MAX)
                throw std::runtime_error("invalid installed file geometry: " + file.name);
            file.name = guest_name(file.name);
            index.push_back(index.size());
        }
        std::sort(index.begin(), index.end(),
            [&](std::size_t a, std::size_t b) { return files[a].name < files[b].name; });
        return result;
    }

    std::size_t size() const { return files_.size(); }
    const Component &operator[](std::size_t i) const { return files_[i]; }
    std::optional<std::size_t> find(std::string_view name) const {
        const auto it = std::lower_bound(by_name_.begin(), by_name_.end(), name,
            [&](std::size_t i, std::string_view key) { return files_[i].name < key; });
        if (it != by_name_.end() && files_[*it].name == name) return *it;
        return std::nullopt;
    }

    // Pin the original mount until the final byte, including exact padding.
    // A request may not cross an extent even into another retained file.
    std::function<void(void *)> prepare_sectors(std::shared_ptr<const void> owner,
                                              std::uint32_t sector, std::uint32_t count) const {
        if (!owner || !count) return {};
        const auto offset = std::uint64_t{sector} * SectorBytes;
        const auto size = std::uint64_t{count} * SectorBytes;
        const auto &files = files_;
        const auto next = std::upper_bound(files.begin(), files.end(), offset,
            [](std::uint64_t at, const Component &file) { return at < file.start; });
        if (next == files.begin()) return {};
        const auto &file = *std::prev(next);
        const auto relative = offset - file.start;
        if (relative >= file.size) return {};
        const auto payload = std::min(size, file.size - relative);
        const auto tail = size - payload;
        if (tail > file.last_sector.size()) return {};
        // The shared mount owns the admitted source and the exact final sector.
        return [file = std::shared_ptr<const Component>(std::move(owner), &file), relative, payload, tail](void *out) {
            if (!out) throw std::runtime_error("missing destination for installed sector read");
            auto *dest = static_cast<char *>(out);
            file->read(relative, dest, static_cast<std::size_t>(payload));
            if (tail) std::memcpy(dest + payload, file->last_sector.data(), static_cast<std::size_t>(tail));
        };
    }
private:
    std::vector<Component> files_;
    std::vector<std::size_t> by_name_;
};
#endif

} // namespace ps2::installed_file
