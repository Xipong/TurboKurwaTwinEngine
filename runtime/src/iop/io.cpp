// A media adapter resolves a disc file and supplies the console's ROM
// territory. Cursor, ROM bytes and transfer publication share one path.
#include "iop/io.hpp"
#include "iop/io_media.hpp"
#include "disc/transfer.hpp"
#include "iop/file_cursor.hpp"
#include "iop/kernel.hpp"
#include "iop/read_publication.hpp"
#include "ps2/state.hpp"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <utility>
#include <map>

namespace ps2::iop::io {

namespace {

constexpr int kNoEntry = -2;
constexpr int kBadFd = -9;
constexpr int kTooMany = -24;

struct File : FileCursor {
    std::string name;
    DiscFile source;
    std::uint32_t size = 0;
    bool in_memory = false;
    decltype(rom_version('J')) version{};

    bool bind(const std::string &path) {
        name = path;
        in_memory = path == romver_name;
        if (!in_memory) return source.bind(path, size);
        version = rom_version(rom_region());
        size = static_cast<std::uint32_t>(version.size());
        return true;
    }

    void read(void *out, std::uint32_t bytes) const {
        if (!out) throw std::runtime_error("missing IOP file destination");
        if (in_memory) std::memcpy(out, version.data() + position, bytes);
        else source.read(position, out, bytes);
    }
};

std::map<int, File> g_files;

// The drivers that games' modules add with AddDrv (ioman 1.4, the iomanX layout: an iop_device_t with the name at +0 and the ops table
// at +16, whose first two entries are init and deinit; 16 places, ps2sdk iomanX.c, AFL-2.0). Only AddDrv and DelDrv use it so far:
// driver registrations and their guest addresses share the lifetime of IOP RAM.
struct Device {
    std::string name;
    std::uint32_t address;
};
constexpr std::size_t kMaxDevices = 16;
std::vector<Device> g_devices;

std::string lower_device(std::string d) {
    for (char &ch : d) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    while (!d.empty() && std::isdigit(static_cast<unsigned char>(d.back()))) d.pop_back();
    return d;
}

std::string device_of(const std::string &path) {
    const auto colon = path.find(':');
    return lower_device(colon == std::string::npos ? "" : path.substr(0, colon));
}

int allocate() {
    for (int fd = kFirstFile; fd < kFileLimit; ++fd)
        if (!g_files.count(fd)) return fd;
    return kTooMany;
}

}

int open(const std::string &path, std::uint32_t flags) {
    if (path.size() > max_path) return kNoEntry;
    const auto device = device_of(path);
    const bool version = device == "rom" && path.substr(path.find(':') + 1) == "ROMVER";
    if (!version && device != "cdrom") return kNoEntry;
    const auto name = version ? std::string(romver_name) : path;
    File file;
    if (!file.bind(name)) return kNoEntry;
    const int fd = allocate();
    if (fd < 0) return fd;
    g_files.emplace(fd, std::move(file));
    if (kernel::g_trace_hle) std::fprintf(stderr, "[io] open %s (flags 0x%X) -> %d\n", path.c_str(), flags, fd);
    return fd;
}

int close(int fd) { return g_files.erase(fd) ? 0 : kBadFd; }

namespace {
template<class Read>
int read_extent(int fd, std::uint32_t requested, Read read) {
    const auto it = g_files.find(fd);
    if (it == g_files.end()) return kBadFd;
    auto &file = it->second;
    return file.read_extent(file.size, requested, [&](std::uint32_t n) { read(file, n); });
}
}

int read(int fd, std::uint8_t *out, std::uint32_t size) {
    return read_extent(fd, size, [out](const File &file, std::uint32_t n) {
        file.read(out, n);
    });
}

int read_to(int fd, std::uint32_t size, const disc::ByteSink &sink) {
    return read_extent(fd, size, [&](const File &file, std::uint32_t n) {
        disc::detail::stage(n, sink, [&](void *out) { file.read(out, n); });
    });
}

int read_to_iop(int fd, std::uint32_t dst, std::uint32_t size) {
    return read_to(fd, size, [dst](std::size_t offset, const std::uint8_t *data, std::size_t count) {
        publish_read(dst + static_cast<std::uint32_t>(offset), data, count);
    });
}

int write(int fd, const std::uint8_t *, std::uint32_t size) {
    if (fd == 1 || fd == 2) return static_cast<int>(size);
    return g_files.count(fd) ? static_cast<int>(size) : kBadFd;
}

std::int64_t seek(int fd, std::int64_t offset, int whence) {
    auto it = g_files.find(fd);
    if (it == g_files.end()) return kBadFd;
    File &f = it->second;
    return f.seek(f.size, offset, whence);
}

bool stat(const std::string &path, std::uint32_t &mode, std::uint32_t &size) {
    if (device_of(path) != "cdrom") return false;
    const auto entry = disc::find(path);
    if (!entry) return false;
    mode = entry->directory ? 0x0027u : 0x0017u;
    size = entry->size;
    return true;
}

void reset() {
    g_files.clear();
    g_devices.clear();
}

void state(ps2::state::Stream &s) {
    s.tag("files");
    const auto count = s.count(g_devices.size(), kMaxDevices);
    std::vector<Device> devices;
    if (s.loading()) devices.resize(count);
    for (auto &device : s.loading() ? devices : g_devices) {
        s.str(device.name, 256);
        s.pod(device.address);
    }
    s.keyed_map(g_files, [&s](int fd, File &f) {
        auto path = f.name;
        s.str(path, max_path);
        auto size = f.size;
        s.fields(size, f.position);
        if (s.loading()) {
            f.validate(fd, size);
            if (path != romver_name && device_of(path) != "cdrom")
                throw std::runtime_error("invalid checkpoint file name");
            if (!f.bind(path) || f.size != size)
                throw std::runtime_error("checkpoint file missing or changed");
        }
    }, kFileLimit - kFirstFile);
    if (s.loading()) g_devices.swap(devices);
}

}

namespace ps2::iop {
void fill_ram(const char *what, std::uint32_t dst, std::uint8_t value, std::uint64_t n);
}

namespace ps2::iop::kernel {

namespace {

// A driver's init or deinit runs inside the ioman call, as on the console: the HLE call goes on into the driver's function, with the
// device as its argument, and that returns to `back`, which finishes the ioman call. The caller's return address and the device wait on
// the guest stack (above the 16 bytes the callee may use for its arguments), so a state saved while the driver runs keeps them.
void call_driver(Cpu &c, std::uint32_t function, std::uint32_t device, std::uint32_t back) {
    c.r[29] -= 32;
    write32(c.r[29] + 16, c.r[31]);
    write32(c.r[29] + 20, device);
    c.r[4] = device;
    c.r[31] = back;
    c.pc = function;
    c.npc = function + 4;
}

void back_from_driver(Cpu &c, std::uint32_t &device) {
    const std::uint32_t ra = read32(c.r[29] + 16);
    device = read32(c.r[29] + 20);
    c.r[29] += 32;
    c.r[31] = ra;
    c.pc = ra;
    c.npc = ra + 4;
}

std::uint32_t g_added_back = 0, g_deleted_back = 0;    // where the two return stubs are now
std::uint32_t g_added_boot = 0, g_deleted_boot = 0;    // where this boot made them (set by install_io_stubs)

}

void install_io() {
    io::reset();
    register_hle_library("ioman", 0x0104);
    def("ioman", 4, "open", [](Cpu &c) { c.r[2] = static_cast<std::uint32_t>(io::open(ram_string(arg(c, 0)), arg(c, 1))); });
    def("ioman", 5, "close", [](Cpu &c) { c.r[2] = static_cast<std::uint32_t>(io::close(static_cast<int>(arg(c, 0)))); });
    def("ioman", 6, "read", [](Cpu &c) {
        // More than the IOP's whole memory cannot land anywhere: cut, so a bad size does not ask the host for up to 4 GiB.
        std::uint32_t size = arg(c, 2);
        if (size > kRamSize) { bad_span("ioman read", arg(c, 1), size, "cut to 2 MiB"); size = kRamSize; }
        c.r[2] = static_cast<std::uint32_t>(io::read_to_iop(static_cast<int>(arg(c, 0)), arg(c, 1), size));
    });
    def("ioman", 7, "write", [](Cpu &c) {
        if (arg(c, 0) == 1 || arg(c, 0) == 2) std::fprintf(stderr, "[iop-tty] %s", ram_string(arg(c, 1), arg(c, 2)).c_str());
        c.r[2] = static_cast<std::uint32_t>(io::write(static_cast<int>(arg(c, 0)), nullptr, arg(c, 2)));
    });
    def("ioman", 8, "lseek", [](Cpu &c) {
        c.r[2] = static_cast<std::uint32_t>(io::seek(static_cast<int>(arg(c, 0)), static_cast<std::int32_t>(arg(c, 1)), static_cast<int>(arg(c, 2))));
    });
    def("ioman", 16, "getstat", [](Cpu &c) {
        std::uint32_t mode = 0, size = 0;
        if (!io::stat(ram_string(arg(c, 0)), mode, size)) { c.r[2] = static_cast<std::uint32_t>(-2); return; }
        const std::uint32_t p = arg(c, 1);
        fill_ram("ioman getstat", p, 0, 40);
        write32(p, mode);
        write32(p + 8, size);
        c.r[2] = 0;
    });
    // AddDrv(device) and DelDrv(name) as ps2sdk's iomanX does them: a free place (16) or the name, then the driver's init (deinit), whose
    // result below 0 makes the call fail and keeps the table as it was. Every call is shown: a game adds few drivers, and a driver that is
    // missing or fails is worth seeing in a tester's log. Their two return stubs come from install_io_stubs, after the rest of the boot.
    def("ioman", 20, "AddDrv", [](Cpu &c) {
        const std::uint32_t device = arg(c, 0), ops = read32(device + 16), init = ops ? read32(ops) : 0;
        const std::string name = ram_string(read32(device));
        std::fprintf(stderr, "[io] AddDrv %s (device 0x%08X, init 0x%08X, ra 0x%08X)\n", name.c_str(), device, init, c.r[31]);
        if (io::g_devices.size() >= io::kMaxDevices) { c.r[2] = static_cast<std::uint32_t>(-1); return; }
        io::g_devices.push_back(io::Device{name, device});
        if (init) call_driver(c, init, device, g_added_back);
        else c.r[2] = 0;
    });
    def("ioman", 21, "DelDrv", [](Cpu &c) {
        const std::string name = ram_string(arg(c, 0));
        const auto it = std::find_if(io::g_devices.begin(), io::g_devices.end(), [&](const io::Device &d) { return d.name == name; });
        std::fprintf(stderr, "[io] DelDrv %s%s\n", name.c_str(), it == io::g_devices.end() ? ": no such driver" : "");
        if (it == io::g_devices.end()) { c.r[2] = static_cast<std::uint32_t>(-1); return; }
        const std::uint32_t device = it->address, ops = read32(device + 16), deinit = ops ? read32(ops + 4) : 0;
        if (deinit) { call_driver(c, deinit, device, g_deleted_back); return; }
        io::g_devices.erase(it);
        c.r[2] = 0;
    });
    // Unsupported IOMAN operations return the device error instead of
    // accidentally reporting success to guest code.
    struct Missing { std::uint32_t index; const char *name; bool path; };
    static constexpr Missing kMissing[] = {{9, "ioctl", false},  {10, "remove", true}, {11, "mkdir", true}, {12, "rmdir", true},
                                       {13, "dopen", true},  {14, "dclose", false}, {15, "dread", false}, {17, "chstat", true},
                                       {25, "rename", true}, {27, "sync", true},   {31, "devctl", true}};
    const auto bind_missing = []<std::size_t Index>() {
        def("ioman", kMissing[Index].index, kMissing[Index].name, [](Cpu &c) {
            constexpr auto m = kMissing[Index];
            static bool said = false;
            if (!said) {
                said = true;
                if (m.path) std::fprintf(stderr, "[io] unsupported ioman %s(%s), ra 0x%08X\n", m.name, ram_string(arg(c, 0)).c_str(), c.r[31]);
                else std::fprintf(stderr, "[io] unsupported ioman %s(%d), ra 0x%08X\n", m.name, static_cast<int>(arg(c, 0)), c.r[31]);
            }
            c.r[2] = static_cast<std::uint32_t>(-1);
        });
    };
    [&]<std::size_t... Indices>(std::index_sequence<Indices...>) {
        (bind_missing.template operator()<Indices>(), ...);
    }(std::make_index_sequence<std::size(kMissing)>{});
}

// The return stubs of AddDrv and DelDrv. The boot hands out the kernel area's stubs one after the other, and a saved state keeps
// their addresses and the words in them in its memory image, so a stub that comes before the others moves all of them: a state
// saved before these two existed then loaded with the RPC loop's stubs at other addresses and the IOP's sound and disc calls
// never finished. These come last (after install_sif), so every older address stays where it was.
void install_io_stubs() {
    g_added_back = hle_stub([](Cpu &c) {
        std::uint32_t device = 0;
        back_from_driver(c, device);
        const auto result = static_cast<std::int32_t>(c.r[2]);
        if (result < 0) {
            std::erase_if(io::g_devices, [&](const io::Device &d) { return d.address == device; });
            std::fprintf(stderr, "[io] AddDrv: the init of driver 0x%08X failed (%d)\n", device, result);
        }
        c.r[2] = result < 0 ? static_cast<std::uint32_t>(-1) : 0;
    });
    g_deleted_back = hle_stub([](Cpu &c) {
        std::uint32_t device = 0;
        back_from_driver(c, device);
        const auto result = static_cast<std::int32_t>(c.r[2]);
        if (result < 0) std::fprintf(stderr, "[io] DelDrv: the deinit of driver 0x%08X failed (%d)\n", device, result);
        else std::erase_if(io::g_devices, [&](const io::Device &d) { return d.address == device; });
        c.r[2] = result < 0 ? static_cast<std::uint32_t>(-1) : 0;
    });
    g_added_boot = g_added_back;
    g_deleted_boot = g_deleted_back;
}

// A state saved when these two stubs came first in the kernel area (before the RPC loop's) keeps them at `first` and `first + 16`; any
// other state has them where this boot made them (`first` is 0). Adds the moves from where they are now, and notes the new places.
void plan_io_stubs(std::vector<std::pair<std::uint32_t, std::uint32_t>> &moves, std::uint32_t first) {
    const std::uint32_t added = first ? first : g_added_boot, deleted = first ? first + 16 : g_deleted_boot;
    moves.emplace_back(g_added_back, added);
    moves.emplace_back(g_deleted_back, deleted);
    g_added_back = added;
    g_deleted_back = deleted;
}

}
