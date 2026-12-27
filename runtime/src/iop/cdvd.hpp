#pragma once

#include "iop/kernel.hpp"
#include "ps2/disc.hpp"
#include "ps2/system.hpp"

#include <array>
#include <cstdio>
#include <ctime>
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
    // What sceCdSC (#50) keeps for its callers, with the values cdvdman starts with (ps2sdk cdvdman.c, AFL-2.0).
    std::uint32_t stream_flag = 0;
    std::int32_t sync_timeout = 15000;    // milliseconds
    std::int32_t stream_timeout = 5000;   // milliseconds
    std::int32_t read_timeout = 0;
    std::int32_t spin_control = 0;
    std::int32_t ee_call = 0;             // the EE's N command that runs (cdvdfsv tells it with code 0xFFFFFFF6)
};
inline CdState drive;

inline void write_clock(std::uint32_t p) {
    const auto clock = disc_clock();
    for (std::uint32_t i = 0; i < clock.size(); ++i) write8(p + i, clock[i]);
}

inline void finish_read() {
    drive.busy = false;
    for (int id : drive.sync_waiters)
        if (Thread *t = thread(id)) wake(*t, 0);
    if (!drive.sync_waiters.empty()) reschedule();
    drive.sync_waiters.clear();
    if (drive.callback) call_guest(drive.callback, 1);
}

// Media supplies the issue path. Installed readers stage a retained source,
// while an optical reader starts probing and charges a virtual transfer.
template<auto issue>
bool start_read(std::uint32_t lsn, std::uint32_t sectors, std::uint32_t buffer) {
    if (drive.busy) return false;
    sectors = iop_disc_sector_count("sceCdRead", buffer, sectors);
    drive.busy = true;
    drive.error = 0;
    const Job job{kJobCdRead, lsn, sectors, buffer};
    issue(job);
    return true;
}

// Preserve each adapter's HLE slot order, including optional exports between
// the common groups. The binder may use either a function pointer or a closure.
template<auto issue>
void install_commands(auto def) {
    def("cdvdman", 4, "sceCdInit", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 5, "sceCdStandby", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 6, "sceCdRead", [](Cpu &c) {
        if (g_trace_hle) std::fprintf(stderr, "[cdvd] read lsn %u count %u to 0x%08X\n", c.r[4], c.r[5], c.r[6]);
        c.r[2] = start_read<issue>(c.r[4], c.r[5], c.r[6]) ? 1u : 0u;
    });
    def("cdvdman", 7, "sceCdSeek", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 8, "sceCdGetError", [](Cpu &c) { c.r[2] = drive.error; });
    def("cdvdman", 10, "sceCdSearchFile", [](Cpu &c) {
        const std::string name = ram_string(c.r[5], 256);
        const auto entry = disc::find(name);
        if (!entry) { c.r[2] = 0; return; }
        const std::uint32_t p = c.r[4];
        write32(p, entry->sector);
        write32(p + 4, entry->size);
        const std::string base = name.substr(name.find_last_of("\\/") == std::string::npos ? 0 : name.find_last_of("\\/") + 1);
        for (std::uint32_t i = 0; i < 16; ++i) write8(p + 8 + i, i < base.size() ? static_cast<std::uint8_t>(base[i]) : 0);
        c.r[2] = 1;
    });
    def("cdvdman", 11, "sceCdSync", [](Cpu &c) {
        if (c.r[4] == 1 || c.r[4] == 17) { c.r[2] = drive.busy ? 1u : 0u; return; }
        c.r[2] = 0;
        if (!drive.busy || !current()) return;
        drive.sync_waiters.push_back(current()->id);
        block(c, kWaitHle, 0);
    });
    def("cdvdman", 12, "sceCdGetDiskType", [](Cpu &c) { c.r[2] = 0x14; });
    def("cdvdman", 13, "sceCdDiskReady", [](Cpu &c) { c.r[2] = 2; });
    def("cdvdman", 14, "sceCdTrayReq", [](Cpu &c) { if (c.r[5]) write32(c.r[5], 0); c.r[2] = 1; });
    def("cdvdman", 15, "sceCdStop", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 22, "sceCdRI", [](Cpu &c) {
        for (std::uint32_t i = 0; i < 8; ++i) write8(c.r[4] + i, 0);
        if (c.r[5]) write32(c.r[5], 0);
        c.r[2] = 1;
    });
    def("cdvdman", 24, "sceCdReadClock", [](Cpu &c) {
        write_clock(c.r[4]);
        c.r[2] = 1;
    });
}

inline void install_control(auto def) {
    // sceCdSC(code, param) is cdvdman's back door for the other IOP modules of the disc system (cdvdstm, cdvdfsv, mcman, a game's own):
    // `code` is a negative number that picks a value to read or set, `param` is a pointer to an int for some of them. The answers of the
    // codes a disc in a working drive gives are here; a code that cdvdman does not know answers 0, as it does. Not answered (they hand out
    // pointers into cdvdman's own variables, or event flags this driver does not create): 0xFFFFFFF0, 0xFFFFFFF2, 0xFFFFFFF5 (the
    // interrupt event flag's id, what the stream module cdvdstm asks for when it starts, public issue 57), 0xFFFFFFE7 (the S command's flag)
    // and 0xFFFFFFE9 (the second layer's sector change). They read 0, and a WaitEventFlag on 0 fails at once instead of waiting, which
    // suits a drive that is always ready.
    def("cdvdman", 50, "sceCdSC", [](Cpu &c) {
        const std::uint32_t code = c.r[4], param = c.r[5];
        c.r[2] = 0;
        switch (code) {
        case 0xFFFFFFFFu: case 0: case 1: case 2:  // the last error goes to *param; codes 0 to 2 also set the stream flag, -1 reads it
            if (param) write32(param, drive.error & 0xFF);
            if (code != 0xFFFFFFFFu) drive.stream_flag = code;
            c.r[2] = drive.stream_flag;
            break;
        case 0xFFFFFFFEu:  // set the last error from the byte at *param
            if (param) { drive.error = read8(param); c.r[2] = drive.error; }
            break;
        case 0xFFFFFFFDu: c.r[2] = drive.busy ? 1u : 0u; break;  // a read is running
        case 0xFFFFFFFCu: c.r[2] = 0; break;                    // the disc's key is not set (no copy-protected disc here)
        case 0xFFFFFFF8u: if (param) drive.spin_control = static_cast<std::int32_t>(read32(param)); c.r[2] = 1; break;
        case 0xFFFFFFF7u: c.r[2] = 0x0226; break;               // cdvdman's version, 2.38 (IRX_ID("cdvd_driver", 2, 38))
        case 0xFFFFFFF6u:                                       // cdvdfsv: the EE's N command that runs now, 0 when none
            if (param) { drive.ee_call = static_cast<std::int32_t>(read32(param)); c.r[2] = static_cast<std::uint32_t>(drive.ee_call); }
            break;
        case 0xFFFFFFF4u: c.r[2] = 1; break;                    // the disc's kind fits the drive's mode: always
        case 0xFFFFFFF3u: c.r[2] = 1; break;                    // set the drive's mode from the boot mode (nothing to set)
        case 0xFFFFFFF1u: c.r[2] = static_cast<std::uint32_t>(drive.sync_timeout); break;
        case 0xFFFFFFEFu: c.r[2] = static_cast<std::uint32_t>(drive.stream_timeout); break;
        case 0xFFFFFFEEu: if (param) drive.read_timeout = static_cast<std::int32_t>(read32(param)); break;
        case 0xFFFFFFEAu: c.r[2] = 1; break;                    // the disc's layer information was read
        case 0xFFFFFFE6u: if (param) write32(param, 0); break;  // no power-off callback (sceCdPOffCallback); its user data is 0
        default: break;
        }
    });
}

inline void install_status(auto def) {
    def("cdvdman", 28, "sceCdStatus", [](Cpu &c) { c.r[2] = drive.busy ? 0x06u : 0x0Au; });
    def("cdvdman", 37, "sceCdCallback", [](Cpu &c) { c.r[2] = drive.callback; drive.callback = c.r[4]; });
    def("cdvdman", 38, "sceCdPause", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 39, "sceCdBreak", [](Cpu &c) { c.r[2] = 1; });
}

} // namespace cdvd
} // namespace ps2::iop::kernel
