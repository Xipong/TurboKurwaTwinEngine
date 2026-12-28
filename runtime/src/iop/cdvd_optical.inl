#include "iop/cdvd.hpp"
#include "iop/read_publication.hpp"
#include <algorithm>
#include <cstdlib>

namespace ps2::iop::kernel::cdvd::optical {

// Position is a transient estimate. Saved jobs do not contain a start time.
inline std::uint64_t read_start = 0;
inline std::uint32_t read_sectors = 0;

// Buffered sectors are delivered from the medium when the IOP asks for them.
struct StreamState {
    std::uint32_t buffer_sectors = 0;  // sceCdStInit: the ring buffer's size
    std::uint32_t bank_sectors = 0;
    std::uint32_t buffer_address = 0;
    std::uint32_t position = 0;        // the next sector sceCdStRead delivers
    bool active = false;
};
inline StreamState g_st;

// PS2_TRACE_CD=1 prints every stream call (sceCdSt*) of the IOP.
inline bool trace_cd() {
    static const bool on = std::getenv("PS2_TRACE_CD") != nullptr;
    return on;
}

inline void issue_read(const Job &job) {
    read_start = now();
    read_sectors = job.b;
    disc::ready(job.a, job.b);
    schedule(read_start + read_cycles(job.b), job);
}

inline bool deliver_read(const Job &j) {
    if (!disc::ready(j.a, j.b)) {
        schedule(now() + usec_to_cycles(1000), j);
        return false;
    }
    read_disc_to_iop(j.a, j.b, j.c);
    read_sectors = 0;
    return true;
}

inline void install() {
    read_sectors = 0;
    g_st = {};
    register_hle_library("cdvdman", 0x0101);
    cdvd::install<issue_read, deliver_read>();
    // #44 sceCdGetReadPos (ps2sdk iop/cdvd/cdvdman/src/exports.tab and cdvdman.c, AFL-2.0): how many bytes of the running sceCdRead have
    // reached memory; 0 when no read runs. The disc here is read in one piece when the read's time is up, so the answer grows evenly with
    // the time the read takes (whole sectors of 0x800 bytes, always below the total while it runs).
    def("cdvdman", 44, "sceCdGetReadPos", [](Cpu &c) {
        c.r[2] = 0;
        if (!cdvd::drive.busy || !read_sectors) return;
        const std::uint64_t whole = read_cycles(read_sectors), spent = now() > read_start ? now() - read_start : 0;
        const std::uint64_t done = spent >= whole ? read_sectors - 1 : spent * read_sectors / whole;
        c.r[2] = static_cast<std::uint32_t>(done * disc::kSector);
    });
    cdvd::install_control(def);
    // sceCdRC exposes the same clock with the high bit of the month clear.
    def("cdvdman", 51, "sceCdRC", [](Cpu &c) {
        if (!arg(c, 0)) { c.r[2] = 0; return; }
        cdvd::write_clock(arg(c, 0));
        c.r[2] = 1;
    });
    // sceCdRM writes the 16-byte model name and a success status.
    def("cdvdman", 64, "sceCdRM", [](Cpu &c) {
        for (std::uint32_t i = 0; i < 16; ++i) write8(arg(c, 0) + i, static_cast<std::uint8_t>(kModel[i]));
        if (arg(c, 1)) write32(arg(c, 1), 0);
        c.r[2] = 1;
    });
    cdvd::install_status(def);
    // The stream functions, numbered in the alphabetical order of the library's export table (Init, Read, Seek, Start, Stat, Stop).
    def("cdvdman", 56, "sceCdStInit", [](Cpu &c) {
        g_st = StreamState{};
        if (trace_cd()) std::fprintf(stderr, "[cd] StInit buffer %u bank %u at 0x%08X\n", arg(c, 0), arg(c, 1), arg(c, 2));
        g_st.buffer_sectors = arg(c, 0);
        g_st.bank_sectors = arg(c, 1);
        g_st.buffer_address = arg(c, 2);
        c.r[2] = 1;
    });
    def("cdvdman", 57, "sceCdStRead", [](Cpu &c) {
        // (sectors, destination in IOP memory, mode 0 = wait / 1 = do not wait, error out): returns the sectors delivered
        const std::uint32_t dst = arg(c, 1), error = arg(c, 3);
        const std::uint32_t sectors = iop_disc_sector_count("sceCdStRead", dst, arg(c, 0));
        if (trace_cd()) std::fprintf(stderr, "[cd] StRead %u sectors from %u to 0x%08X mode %u\n", sectors, g_st.position, dst, arg(c, 2));
        if (error) write32(error, 0);
        if (!g_st.active || sectors == 0 || (dst & 0x1FFFFFFFu) >= kRamSize) { c.r[2] = 0; return; }
        read_disc_to_iop(g_st.position, sectors, dst);
        g_st.position += sectors;
        c.r[2] = sectors;
    });
    def("cdvdman", 58, "sceCdStSeek", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StSeek %u (was at %u)\n", arg(c, 0), g_st.position);
        g_st.position = arg(c, 0);
        disc::ready(g_st.position, g_st.buffer_sectors ? g_st.buffer_sectors : 16u);
        c.r[2] = 1;
    });
    def("cdvdman", 59, "sceCdStStart", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StStart %u (was at %u)\n", arg(c, 0), g_st.position);
        g_st.position = arg(c, 0);
        g_st.active = true;
        disc::ready(g_st.position, g_st.buffer_sectors ? g_st.buffer_sectors : 16u);
        c.r[2] = 1;
    });
    def("cdvdman", 60, "sceCdStStat", [](Cpu &c) {
        c.r[2] = g_st.active ? g_st.buffer_sectors : 0u;
        if (trace_cd()) std::fprintf(stderr, "[cd] StStat -> %u (position %u)\n", c.r[2], g_st.position);
    });
    def("cdvdman", 61, "sceCdStStop", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StStop at %u\n", g_st.position);
        g_st.active = false;
        c.r[2] = 1;
    });
    def("cdvdman", 74, "sceCdPowerOff", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 75, "sceCdMmode", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 78, "sceCdPOffCallback", [](Cpu &c) { c.r[2] = 0; });
    def("cdvdman", 83, "sceCdReadDvdDualInfo", [](Cpu &c) {
        write32(arg(c, 0), disc::layer1_start() ? 1u : 0u);
        write32(arg(c, 1), disc::layer1_start());
        c.r[2] = 1;
    });
    def("cdvdman", 84, "sceCdLayerSearchFile", [](Cpu &c) {  // (file, path, layer)
        const std::string name = ram_string(arg(c, 1), 256);
        const auto entry = disc::find(name, static_cast<int>(arg(c, 2)));
        if (!entry) { c.r[2] = 0; return; }
        write32(arg(c, 0), entry->sector);
        write32(arg(c, 0) + 4, entry->size);
        c.r[2] = 1;
    });
}

} // namespace ps2::iop::kernel::cdvd::optical
