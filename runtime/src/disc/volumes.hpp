#pragma once

#include "ps2/os.hpp"
#include "ps2/positioned_file.hpp"
#ifndef _WIN32
#include <fcntl.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps2::disc::detail {
// One retained handle for an image or a volume. Discovery and reads must
// address the same file, using 64-bit offsets on every supported host.
class ImageFile {
    static positioned_file::Handle open_image(const std::string &path) {
        // Optical media keeps its explicit user-selected path semantics
        // (including symlinks); installed layout admission is a separate API.
#ifdef _WIN32
        return positioned_file::Handle(CreateFileW(os::path(path).c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
#else
        return positioned_file::Handle(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
#endif
    }

    positioned_file::Handle handle_;
    std::uint64_t size_ = 0;
public:
    explicit ImageFile(const std::string &path)
        : handle_(open_image(path)), size_(positioned_file::regular_extent(handle_).value_or(0)) {}

    std::uint64_t size() const { return size_; }

    std::size_t read(std::uint64_t at, void *target, std::size_t bytes) const {
        if (at >= size_) return 0;
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(bytes, size_ - at));
        return positioned_file::read_at(handle_, at, target, count).bytes;
    }
};

struct Volume {
    const char *name;
    std::uint64_t begin;
};

bool open_media(const std::string &path, std::span<const Volume> layout, std::uint64_t size);

class Volumes {
    struct Part {
        std::uint64_t begin;
        ImageFile file;
    };
    std::vector<Part> parts_;
public:
    Volumes(const std::filesystem::path &root, std::span<const Volume> layout, std::uint64_t size) {
        if (layout.empty() || layout.front().begin != 0)
            throw std::invalid_argument("[disc] volume layout must start at zero");
        parts_.reserve(layout.size());
        for (std::size_t i = 0; i < layout.size(); ++i) {
            const auto [name, begin] = layout[i];
            const auto end = i + 1 == layout.size() ? size : layout[i + 1].begin;
            auto &part = parts_.emplace_back(Part{begin, ImageFile(os::utf8(root / name))});
            if (end <= begin || part.file.size() != end - begin)
                throw std::runtime_error(std::string("[disc] missing or incomplete volume ") + name);
        }
    }

    std::size_t read(std::uint64_t at, void *target, std::size_t bytes) const {
        std::size_t copied = 0;
        for (const auto &part : parts_) {
            if (copied == bytes || at < part.begin) break;
            const auto offset = at - part.begin;
            if (offset >= part.file.size()) continue;
            const auto take = static_cast<std::size_t>(std::min<std::uint64_t>(part.file.size() - offset, bytes - copied));
            const auto got = part.file.read(offset, static_cast<char *>(target) + copied, take);
            copied += got;
            if (got != take) break;
            at += got;
        }
        return copied;
    }
};
} // namespace ps2::disc::detail
