#pragma once

#include "iop/kernel.hpp"
#include "ps2/disc.hpp"
#include "ps2/system.hpp"
#include "ps2/memory.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <optional>
#include <vector>

namespace ps2::iop::kernel {

// More sectors than fit in the IOP's 2 MiB are cut to 2 MiB: the memory is mirrored, so more would only write over the same bytes
// again, and a bad count must not ask the host for a buffer of up to 8 TB.
inline std::uint32_t iop_disc_sector_count(const char *what, std::uint32_t dst, std::uint32_t sectors) {
    constexpr std::uint32_t kMost = kRamSize / disc::kSector;
    if (sectors <= kMost) return sectors;
    bad_span(what, dst, std::uint64_t{sectors} * disc::kSector, "cut to 2 MiB");
    return kMost;
}

// Both RPCs expose the complete console calendar in JST, including day rollover.
inline std::array<std::uint8_t, 8> disc_clock() {
    const auto now = static_cast<std::time_t>(rtc_seconds() + 9 * 3600);
    std::tm date{};
#ifdef _WIN32
    if (gmtime_s(&date, &now)) return {};
#else
    if (!gmtime_r(&now, &date)) return {};
#endif
    const auto bcd = [](int v) { return static_cast<std::uint8_t>(((v / 10) << 4) | (v % 10)); };
    return {0, bcd(date.tm_sec), bcd(date.tm_min), bcd(date.tm_hour), 0,
            bcd(date.tm_mday), bcd(date.tm_mon + 1), bcd(date.tm_year % 100)};
}

namespace cdvd {

struct CdState {
    bool busy = false;
    std::uint32_t callback = 0;
    std::uint32_t error = 0;
    std::vector<int> sync_waiters;
    std::uint64_t read_start = 0;
    std::uint32_t read_sectors = 0;
    // What sceCdSC (#50) keeps for its callers, with the values cdvdman starts with (ps2sdk cdvdman.c, AFL-2.0).
    std::uint32_t stream_flag = 0;
    std::int32_t sync_timeout = 15000;    // milliseconds
    std::int32_t stream_timeout = 5000;   // milliseconds
    std::int32_t read_timeout = 0;
    std::int32_t spin_control = 0;
    std::int32_t ee_call = 0;             // the EE's N command that runs (cdvdfsv tells it with code 0xFFFFFFF6)
};
inline CdState drive;

// CDVD payloads stop at the physical boundary. RPC parameter words below
// instead wrap around it, including an unaligned word in a mirrored alias.
inline auto ee_sink(const Job &job) {
    const std::uint32_t at = job.c & (ps2::kRamSize - 1);
    const auto bytes = static_cast<std::size_t>(job.b) * disc::kSector;
    const auto admitted = std::min<std::size_t>(bytes, ps2::kRamSize - at);
    return [at, admitted](std::size_t offset, const std::uint8_t *data, std::size_t n) {
        if (offset < admitted)
            copy_to_ram(at + static_cast<std::uint32_t>(offset), data, std::min(n, admitted - offset), "cdvd:read");
    };
}

struct Stream {
    bool active = false;
    std::uint32_t position = 0;
    // sceCdStInit supplies the sector capacity and bank count used by sceCdStStat.
    std::uint32_t capacity = 0;
    std::uint32_t banks = 0;
    std::uint32_t buffer_address = 0;
    void configure(std::uint32_t sectors, std::uint32_t bank_count, std::uint32_t address) {
        capacity = sectors;
        banks = bank_count;
        buffer_address = address;
    }

    // A nonblocking IOP read polls the window opened by Start/Seek or the
    // preceding read. A blocking caller owns that position until delivery.
    std::uint64_t since = 0;
    int reader = 0;
    std::uint32_t ticket = 0;
    Thread *waiting() const {
        return waiter(reader, kWaitHle, kJobCdStream);
    }
    void cancel_reader() {
        if (auto *t = waiting()) wake(*t, 0);
        reader = 0;
    }
    void stop() { cancel_reader(); active = false; }
    void seek(std::uint32_t sector);
    void start(std::uint32_t sector) { active = true; seek(sector); }
    void advance(std::uint32_t sectors) { position += sectors; since = now(); }
    bool can_read(std::uint32_t sectors) const { return active && sectors != 0 && !waiting(); }
    std::uint32_t buffered() const { return active ? full() : 0u; }

    // sceCdStStat of a full buffer. cdvdstm.c fills one bank after the other and never the bank the reader is in, so a full buffer holds all
    // banks but one: (banks - 1) times the sectors of a bank.
    std::uint32_t full() const {
        if (!capacity) return 16;
        if (banks < 2) return capacity;
        return (banks - 1) * (capacity / banks);
    }
};
inline Stream stream;

inline void unlink_waiter(const Thread &t) {
    if (t.wait_id == kJobCdRead) std::erase(drive.sync_waiters, t.id);
    if (t.wait_id == kJobCdStream && stream.reader == t.id) stream.reader = 0;
}

enum class ReadSource { disc, stream };

void issue(Job job, ReadSource source);
bool seek(std::uint32_t rpc);
bool complete(const Job &job);
std::uint32_t layer1_start();
std::optional<disc::Entry> find(const std::string &path, int layer);

} // namespace cdvd
} // namespace ps2::iop::kernel
