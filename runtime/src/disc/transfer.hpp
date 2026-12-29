#pragma once

#include "ps2/disc_access.hpp"
#include "ps2/hitch.hpp"
#include "load_stats.hpp"

#include <cstdio>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace ps2::disc::detail {
inline std::string upper(std::string s) {
    for (char &c : s) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    return s;
}

inline bool contains(std::uint64_t size, std::uint64_t offset, std::uint64_t bytes) {
    return offset <= size && bytes <= size - offset;
}

inline std::size_t sector_bytes(std::uint32_t count) {
    const std::uint64_t bytes = std::uint64_t{count} * kSector;
    if (bytes > std::numeric_limits<std::size_t>::max())
        throw std::length_error("[disc] sector request is too large");
    return static_cast<std::size_t>(bytes);
}

class TransferTimer {
    cost::Timer timer_{cost::kDisc};
    const char *operation_;
    std::uint64_t offset_;
    std::size_t size_;
    hitch::Clock::time_point started_{};
public:
    TransferTimer(const char *operation, std::uint64_t offset, std::size_t size)
        : operation_(operation), offset_(offset), size_(size) {
        if (cost::g_on) cost::g_disc_bytes += size;
        if (hitch::on()) started_ = hitch::Clock::now();
    }
    ~TransferTimer() {
        if (!hitch::on()) return;
        const double ms = hitch::ms_since(started_);
        if (ms > hitch::threshold_ms() / 3)
            std::fprintf(stderr, "[hitch] %s of %zu bytes at offset %llu took %.1f ms\n", operation_, size_,
                         static_cast<unsigned long long>(offset_), ms);
    }
};

// One bounded staging buffer per reader thread, reused by sector, named
// file and movie packet reads. A sink can recurse: its outer host bytes must
// remain intact until it returns, so a nested or large read owns a temporary.
struct ReadScratch {
    static constexpr std::size_t limit = 1u << 20;
    std::unique_ptr<std::uint8_t[]> bytes;
    std::size_t capacity = 0;
    bool busy = false;
};
inline thread_local ReadScratch g_read_scratch;

class StagedRead {
public:
    explicit StagedRead(std::size_t size) {
        if (!size) return;
        auto &scratch = g_read_scratch;
        if (scratch.busy || size > ReadScratch::limit) {
            independent_ = std::make_unique_for_overwrite<std::uint8_t[]>(size);
            return;
        }
        if (scratch.capacity < size) {
            // Keep the allocation within the consumer's admitted byte count.
            scratch.bytes = std::make_unique_for_overwrite<std::uint8_t[]>(size);
            scratch.capacity = size;
        }
        borrowed_ = &scratch;
        borrowed_->busy = true;
    }
    ~StagedRead() { if (borrowed_) borrowed_->busy = false; }
    StagedRead(const StagedRead &) = delete;
    StagedRead &operator=(const StagedRead &) = delete;
    std::uint8_t *get() const { return borrowed_ ? borrowed_->bytes.get() : independent_.get(); }
private:
    ReadScratch *borrowed_ = nullptr;
    std::unique_ptr<std::uint8_t[]> independent_;
};

template<class Read>
void stage(std::size_t size, const ByteSink &sink, Read read) {
    if (!size) return;
    if (!sink) throw std::runtime_error("[disc] missing transfer sink");
    StagedRead bytes(size);
    read(bytes.get());
    sink(0, bytes.get(), size);
}

// The caller clears out before lookup, so lookup, allocation and source
// failures all leave the same empty output. Bound untrusted sizes first.
template<class Read>
bool read_whole(std::uint64_t size, std::size_t limit, std::vector<std::uint8_t> &out, Read read) {
    if (size > limit) return false;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (size && read(bytes.data(), bytes.size()) != size) return false;
    out = std::move(bytes);
    return true;
}
} // namespace ps2::disc::detail
