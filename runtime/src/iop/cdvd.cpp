#include "iop/cdvd.hpp"
#include "iop/cdvd_media.hpp"
#include "iop/read_publication.hpp"
#include "ps2/state.hpp"

#include <cctype>
#include <cstdlib>

namespace ps2::iop {
namespace kernel {

void set_disc_error(std::uint32_t error) { cdvd::drive.error=error; }
std::uint32_t disc_error() { return cdvd::drive.error; }

std::vector<std::uint8_t> read_disc_file(const std::string &path) {
    // Whole modules and small text files keep their existing host allocation
    // bound. Installed data is read exactly, without optical-disc zero padding.
    constexpr std::uint32_t kMaxFile = 64u << 20;
    std::vector<std::uint8_t> data;
    disc::read_file(path, kMaxFile, data);
    return data;
}

namespace cdvd {

std::uint32_t layer1_start() { return Media::layer1_start(); }
std::optional<disc::Entry> find(const std::string &path, int layer) { return Media::find(path, layer); }

namespace {
constexpr char kModel[16] = "SCPH-39001";

// A native file has no mechanical seek. A sector image keeps one drive
// clock across raw IOP reads, RPC, streaming and host volume boundaries.
std::uint64_t read_cycles(std::uint32_t sectors) {
    if constexpr (!Media::sector_image) return 0;
    return usec_to_cycles(400 + std::uint64_t{sectors} * 250);
}
} // namespace

bool seek(std::uint32_t rpc) {
    const auto delay = read_cycles(0);
    if (!delay) return true;
    schedule(now() + delay, Job{.kind = kJobFsvComplete, .rpc = rpc});
    return false;
}

void issue(Job job, ReadSource source) {
    const auto deadline = now() + read_cycles(job.b);
    Media::prepare(job, source);
    schedule(deadline, job);
}

static std::uint64_t retry_at() {
    return now() + (Media::sector_image ? usec_to_cycles(1000) : kSlice);
}

bool complete(const Job &job) {
    if (Media::publish(job)) return true;
    schedule(retry_at(), job);
    return false;
}

void Stream::abandon_reader() noexcept {
    Media::cancel_stream();
    reader = 0;
}

void Stream::cancel_reader() {
    if (auto *t = waiting()) wake(*t, 0);
    abandon_reader();
}

void Stream::seek(std::uint32_t sector) {
    cancel_reader();
    position = sector;
    since = now();
    Media::prefetch(position, capacity ? capacity : 16u);
}

namespace {
void finish_stream(const Job &job) {
    // A seek or stop can release a waiter before this event is dispatched.
    // A new call on the same thread must not inherit the previous transfer.
    auto *t = stream.waiting();
    if (!t || job.d != stream.ticket || !stream.active || job.a != stream.position) return;
    if (!complete(job)) return;
    stream.reader = 0;
    stream.advance(job.b);
    wake(*t, job.b);
}

void write_clock(std::uint32_t p) {
    const auto clock = disc_clock();
    for (std::uint32_t i = 0; i < clock.size(); ++i) write8(p + i, clock[i]);
}

void finish_read() {
    drive.busy = false;
    drive.read_start = 0;
    drive.read_sectors = 0;
    for (int id : drive.sync_waiters)
        if (auto *t = waiter(id, kWaitHle, kJobCdRead)) wake(*t, 0);
    drive.sync_waiters.clear();
    if (drive.callback) call_guest(drive.callback, 1);
}

bool start_read(std::uint32_t lsn, std::uint32_t sectors, std::uint32_t buffer) {
    if (drive.busy) return false;
    sectors = iop_disc_sector_count("sceCdRead", buffer, sectors);
    drive.busy = true;
    drive.error = 0;
    const Job job{kJobCdRead, lsn, sectors, buffer};
    drive.read_start = now();
    drive.read_sectors = sectors;
    issue(job, ReadSource::disc);
    return true;
}

void install_commands() {
    def("cdvdman", 4, "sceCdInit", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 5, "sceCdStandby", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 6, "sceCdRead", [](Cpu &c) {
        if (g_trace_hle) std::fprintf(stderr, "[cdvd] read lsn %u count %u to 0x%08X\n", c.r[4], c.r[5], c.r[6]);
        c.r[2] = start_read(c.r[4], c.r[5], c.r[6]) ? 1u : 0u;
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
        if (drive.busy) queue_wait(c, kWaitHle, kJobCdRead, drive.sync_waiters);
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

void install_control() {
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

void install_status() {
    def("cdvdman", 28, "sceCdStatus", [](Cpu &c) { c.r[2] = drive.busy ? 0x06u : 0x0Au; });
    def("cdvdman", 37, "sceCdCallback", [](Cpu &c) { c.r[2] = drive.callback; drive.callback = c.r[4]; });
    def("cdvdman", 38, "sceCdPause", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 39, "sceCdBreak", [](Cpu &c) { c.r[2] = 1; });
}

// PS2_TRACE_CD=1 prints every stream call (sceCdSt*) of the IOP.
bool trace_cd() {
    static const bool on = std::getenv("PS2_TRACE_CD") != nullptr;
    return on;
}

void install() {
    Media::reset();
    drive = {};
    stream = {};
    register_job(kJobCdStream, finish_stream);
    register_job(kJobCdRead, [](const Job &job) {
        if (complete(job)) finish_read();
    });
    install_commands();
    // #44 sceCdGetReadPos (ps2sdk iop/cdvd/cdvdman/src/exports.tab and cdvdman.c, AFL-2.0): how many bytes of the running sceCdRead have
    // reached memory; 0 when no read runs. The disc here is read in one piece when the read's time is up, so the answer grows evenly with
    // the time the read takes (whole sectors of 0x800 bytes, always below the total while it runs).
    def("cdvdman", 44, "sceCdGetReadPos", [](Cpu &c) {
        c.r[2] = 0;
        if (!drive.busy || !drive.read_sectors) return;
        const auto whole = read_cycles(drive.read_sectors);
        const auto tick = now();
        const auto spent = tick > drive.read_start ? tick - drive.read_start : 0;
        if (!whole) return;
        const std::uint64_t done = spent >= whole ? drive.read_sectors - 1 : spent * drive.read_sectors / whole;
        c.r[2] = static_cast<std::uint32_t>(done * disc::kSector);
    });
    install_control();
    // sceCdRC exposes the same clock with the high bit of the month clear.
    def("cdvdman", 51, "sceCdRC", [](Cpu &c) {
        if (!arg(c, 0)) { c.r[2] = 0; return; }
        write_clock(arg(c, 0));
        c.r[2] = 1;
    });
    // sceCdRM writes the 16-byte model name and a success status.
    def("cdvdman", 64, "sceCdRM", [](Cpu &c) {
        for (std::uint32_t i = 0; i < 16; ++i) write8(arg(c, 0) + i, static_cast<std::uint8_t>(kModel[i]));
        if (arg(c, 1)) write32(arg(c, 1), 0);
        c.r[2] = 1;
    });
    install_status();
    // The stream functions, numbered in the alphabetical order of the library's export table (Init, Read, Seek, Start, Stat, Stop).
    def("cdvdman", 56, "sceCdStInit", [](Cpu &c) {
        stream.stop();
        stream.position = 0;
        if (trace_cd()) std::fprintf(stderr, "[cd] StInit buffer %u bank %u at 0x%08X\n", arg(c, 0), arg(c, 1), arg(c, 2));
        stream.configure(arg(c, 0), arg(c, 1), arg(c, 2));
        c.r[2] = 1;
    });
    def("cdvdman", 57, "sceCdStRead", [](Cpu &c) {
        // SCECdvdStreamMode (PS2SDK): STMNBLK = 0, STMBLK = 1.
        const std::uint32_t dst = arg(c, 1), error = arg(c, 3);
        const std::uint32_t sectors = iop_disc_sector_count("sceCdStRead", dst, arg(c, 0));
        if (trace_cd()) std::fprintf(stderr, "[cd] StRead %u sectors from %u to 0x%08X mode %u\n", sectors, stream.position, dst, arg(c, 2));
        if (error) write32(error, 0);
        c.r[2] = 0;
        if (!stream.can_read(sectors) || (dst & 0x1FFFFFFFu) >= kRamSize) return;
        Job job{kJobCdStream, stream.position, sectors, dst};
        const auto due = stream.since + read_cycles(sectors);
        const bool elapsed = now() >= due;
        if (elapsed && Media::publish(job)) {
            stream.advance(sectors);
            c.r[2] = sectors;
            return;
        }
        if (arg(c, 2) != 1 || in_interrupt()) return;
        auto *t = current();
        if (!t) return;
        stream.reader = t->id;
        job.d = ++stream.ticket;
        block(c, kWaitHle, kJobCdStream);
        Media::prepare(job, ReadSource::stream);
        schedule(elapsed ? retry_at() : due, job);
    });
    def("cdvdman", 58, "sceCdStSeek", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StSeek %u (was at %u)\n", arg(c, 0), stream.position);
        stream.seek(arg(c, 0));
        c.r[2] = 1;
    });
    def("cdvdman", 59, "sceCdStStart", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StStart %u (was at %u)\n", arg(c, 0), stream.position);
        stream.start(arg(c, 0));
        c.r[2] = 1;
    });
    def("cdvdman", 60, "sceCdStStat", [](Cpu &c) {
        c.r[2] = stream.buffered();
        if (trace_cd()) std::fprintf(stderr, "[cd] StStat -> %u (position %u)\n", c.r[2], stream.position);
    });
    def("cdvdman", 61, "sceCdStStop", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StStop at %u\n", stream.position);
        stream.stop();
        c.r[2] = 1;
    });
    def("cdvdman", 74, "sceCdPowerOff", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 75, "sceCdMmode", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 78, "sceCdPOffCallback", [](Cpu &c) { c.r[2] = 0; });
    def("cdvdman", 83, "sceCdReadDvdDualInfo", [](Cpu &c) {
        write32(arg(c, 0), layer1_start() ? 1u : 0u);
        write32(arg(c, 1), layer1_start());
        c.r[2] = 1;
    });
    def("cdvdman", 84, "sceCdLayerSearchFile", [](Cpu &c) {  // (file, path, layer)
        const std::string name = ram_string(arg(c, 1), 256);
        const auto entry = find(name, static_cast<int>(arg(c, 2)));
        if (!entry) { c.r[2] = 0; return; }
        write32(arg(c, 0), entry->sector);
        write32(arg(c, 0) + 4, entry->size);
        c.r[2] = 1;
    });
}
} // namespace

} // namespace cdvd

void install_cdvd() { cdvd::install(); }

void cdvd_state(ps2::state::Stream &s) {
    if (s.loading()) cdvd::Media::reset();
    auto &d = cdvd::drive;
    s.tag("cdvd");
    s.fields(d.busy, d.callback, d.error, d.read_start, d.read_sectors,
             d.stream_flag, d.sync_timeout, d.stream_timeout, d.read_timeout,
             d.spin_control, d.ee_call);
    s.vec(d.sync_waiters);
    if (d.read_sectors > kRamSize / disc::kSector || (!d.busy && (d.read_sectors || d.read_start)))
        throw std::runtime_error("invalid CDVD read in checkpoint");
}

bool cd_busy() { return cdvd::drive.busy; }

}

std::int32_t load_module(const std::string &path, const std::string &args, std::function<void(int, int)> done) {
    std::vector<std::uint8_t> data;
    std::string lower = path;
    for (char &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lower.rfind("cdrom", 0) == 0) data = kernel::read_disc_file(path);
    if (data.empty() && lower.rfind("rom0:", 0) != 0) {
        std::fprintf(stderr, "[iop] cannot read module %s\n", path.c_str());
    }
    return load_module_buffer(data, path, args, std::move(done));
}

}
