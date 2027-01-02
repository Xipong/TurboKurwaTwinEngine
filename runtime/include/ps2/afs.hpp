#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ps2::afs {

struct Limits {
    std::uint32_t count, alignment, minimum_bytes, maximum_bytes;
};

// Read only the AFS directory, not the payloads or optional name table.
// A member is a bounded, independently retained source of the same mount.
template<class Source>
class Archive {
    struct Member { std::uint32_t offset, bytes; };
    Source file_{};
    std::vector<Member> members_;

    static std::uint32_t word(const std::uint8_t *p) {
        return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 |
               std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
    }
public:
    static Archive open(Source file, Limits limits) {
        const auto header_bytes = 8 + std::uint64_t(limits.count) * 8;
        if (!file.read || !limits.count || !limits.alignment || header_bytes > file.size ||
            header_bytes > std::numeric_limits<std::size_t>::max()) return {};
        std::vector<std::uint8_t> header(static_cast<std::size_t>(header_bytes));
        file.read(0, header.data(), header.size());
        if (std::memcmp(header.data(), "AFS\0", 4) || word(header.data() + 4) != limits.count) return {};

        Archive result;
        result.members_.reserve(limits.count);
        auto end = header_bytes;
        for (std::size_t i = 0; i < limits.count; ++i) {
            const auto *p = header.data() + 8 + i * 8;
            const Member member{word(p), word(p + 4)};
            if (member.offset < end || member.offset % limits.alignment ||
                member.offset > file.size || member.bytes > file.size - member.offset ||
                member.bytes < limits.minimum_bytes || member.bytes > limits.maximum_bytes) return {};
            end = std::uint64_t(member.offset) + member.bytes;
            result.members_.push_back(member);
        }
        result.file_ = std::move(file);
        return result;
    }

    std::size_t size() const { return members_.size(); }
    Source member(std::size_t ordinal) const {
        if (ordinal >= size()) return {};
        const auto range = members_[ordinal];
        return {file_.mount, range.bytes, [file = file_, range](std::uint64_t offset, void *out, std::size_t count) {
            if (offset > range.bytes || count > range.bytes - offset || (count && !out))
                throw std::runtime_error("AFS member read outside its extent");
            file.read(range.offset + offset, out, count);
        }};
    }
};

} // namespace ps2::afs
