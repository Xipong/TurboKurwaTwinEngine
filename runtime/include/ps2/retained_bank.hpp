#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ps2::installed_file {

// Fixed-width split-file manifest: LE32 size followed by a NUL-terminated
// ASCII basename. These ordinal sources stay open until the
// last lease on the bank is retired. The installer chooses suffix and count.
template<class Handle, std::size_t Count, std::size_t NameBytes>
class RetainedBank {
    static_assert(Count && NameBytes && NameBytes <= SIZE_MAX - 4 && Count <= SIZE_MAX / (NameBytes + 4));
public:
    using ReadFile = void (*)(const Handle &, std::uint64_t, char *, std::size_t);

    // open(filename) returns a held regular file, size(handle) returns its
    // exact byte length and read_file(handle, offset, out, bytes) reads exactly.
    template<class Open, class Size>
    RetainedBank(std::string_view index, std::string_view suffix, Open open, Size size, ReadFile read_file)
        : read_file_(read_file) {
        constexpr auto record_bytes = NameBytes + 4;
        if (!read_file_) throw std::runtime_error("missing installed member reader");
        const auto catalog = open(index);
        std::vector<std::uint8_t> records(Count * record_bytes);
        if (size(catalog) != records.size()) throw std::runtime_error("wrong installed file catalog size");
        read_file_(catalog, 0, reinterpret_cast<char *>(records.data()), records.size());
        std::set<std::string> names;
        members_.reserve(Count);
        for (std::size_t i = 0; i < Count; ++i) {
            const auto *row = records.data() + i * record_bytes;
            const auto length = std::uint32_t(row[0]) | std::uint32_t(row[1]) << 8 |
                                std::uint32_t(row[2]) << 16 | std::uint32_t(row[3]) << 24;
            const auto *name = reinterpret_cast<const char *>(row + 4);
            const auto *end = static_cast<const char *>(std::memchr(name, 0, NameBytes));
            if (!end || !length) throw std::runtime_error("invalid installed file entry");
            const std::string_view path(name, end);
            constexpr std::string_view allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-";
            if (path.size() <= suffix.size() || !path.ends_with(suffix) || path.front() == '.' ||
                path.find_first_not_of(allowed) != path.npos)
                throw std::runtime_error("invalid installed member name");
            std::string key(path);
            for (auto &ch : key) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
            if (!names.emplace(std::move(key)).second) throw std::runtime_error("duplicate installed member");
            auto file = open(path);
            if (size(file) != length) throw std::runtime_error("wrong installed member size");
            members_.push_back({length, std::move(file)});
        }
    }

    std::uint32_t member_size(std::size_t ordinal) const {
        return ordinal < members_.size() ? members_[ordinal].bytes : 0;
    }

    void read_member(std::size_t ordinal, std::uint64_t offset, void *out, std::size_t bytes) const {
        const auto length = member_size(ordinal);
        if (!length || offset > length || bytes > length - offset || (bytes && !out))
            throw std::runtime_error("read outside installed member");
        if (bytes) read_file_(members_[ordinal].file, offset, static_cast<char *>(out), bytes);
    }

private:
    struct Member {
        std::uint32_t bytes;
        Handle file;
    };
    ReadFile read_file_;
    std::vector<Member> members_;
};

} // namespace ps2::installed_file
