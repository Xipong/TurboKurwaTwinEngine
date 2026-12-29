#pragma once

#include "ps2/os.hpp"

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
    std::unique_ptr<std::FILE, decltype(&std::fclose)> handle_{nullptr, &std::fclose};
    std::uint64_t size_ = 0;
#ifdef _WIN32
    static inline const auto seek = &_fseeki64;
    static inline const auto tell = &_ftelli64;
#else
    static_assert(sizeof(off_t) >= 8, "Dual-layer media requires 64-bit offsets");
    static constexpr auto seek = &fseeko;
    static constexpr auto tell = &ftello;
#endif
public:
    explicit ImageFile(const std::string &path) {
        handle_.reset(os::open(path, "rb"));
        auto *file = handle_.get();
        if (!file || seek(file, 0, SEEK_END)) return;
        const auto end = tell(file);
        if (end > 0) size_ = static_cast<std::uint64_t>(end);
    }

    std::uint64_t size() const { return size_; }

    std::size_t read(std::uint64_t at, void *target, std::size_t bytes) {
        if (at >= size_ || seek(handle_.get(), static_cast<std::int64_t>(at), SEEK_SET)) return 0;
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(bytes, size_ - at));
        return std::fread(target, 1, count, handle_.get());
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

    std::size_t read(std::uint64_t at, void *target, std::size_t bytes) {
        std::size_t copied = 0;
        for (auto &part : parts_) {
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
