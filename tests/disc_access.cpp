#include "disc/optical.inl"
#include "disc/optical_read_ahead.hpp"
#include <atomic>
#include <fstream>

// Distinguish the default first layer-one entry from its explicit last entry,
// without duplicating every unique layer-one path in the override index.
static bool layer_keys() {
    namespace disc = ps2::disc;
    constexpr auto sector = disc::kSector;
    std::vector<std::uint8_t> image(160 * sector);
    const auto pvd = [&](unsigned at) {
        auto *p = image.data() + at * sector;
        std::memcpy(p, "\x01" "CD001\x01", 7);
        p[80] = 64;
        p[158] = 20;
        p[167] = 8;
    };
    pvd(16); pvd(80);
    const auto row = [&](auto &at, unsigned lba, std::string name, bool directory = false) {
        auto *p = image.data() + at;
        const auto size = (34 + name.size()) & ~std::size_t(1);
        p[0] = static_cast<std::uint8_t>(size);
        p[2] = static_cast<std::uint8_t>(lba);
        p[11] = 8; // file or directory size: 2048 bytes
        p[25] = directory ? 2 : 0;
        p[32] = static_cast<std::uint8_t>(name.size());
        std::memcpy(p + 33, name.data(), name.size());
        at += size;
    };
    std::size_t root0 = 20 * sector, deep = 22 * sector, root1 = 84 * sector;
    row(root0, 30, "COMMON;1");
    row(root0, 31, "ZERO;1");
    const std::string dir(160, 'D');
    row(root0, 22, dir, true);
    for (unsigned len = 94; len <= 96; ++len) row(deep, len, std::string(len, 'F'));
    row(root1, 33, "COMMON;1");
    row(root1, 34, "ONE;1");
    row(root1, 35, "DUP;1");
    row(root1, 36, "DUP;2");
    row(root1, 37, std::string("X\0Y", 3));
    if (!disc::open("layer-keys", image.size(), [image](auto at, void *out, auto bytes) {
            if (at >= image.size()) return std::size_t{};
            auto n = std::min<std::size_t>(bytes, image.size() - at);
            std::memcpy(out, image.data() + at, n);
            return n;
        })) return false;
    const auto is = [&](const std::string &name, int layer, unsigned lba) {
        const auto entry = layer ? disc::find(name, layer) : disc::find(name);
        return entry && entry->sector == lba && entry->size == sector && !entry->directory;
    };
    for (unsigned len = 94; len <= 96; ++len)
        if (!is("cdrom0:\\" + std::string(160, 'd') + "\\" + std::string(len, 'f') + ";1", 1, len))
            return false; // significant keys 255, 256, 257 bytes
    const auto alias = std::string("foo;before:") + std::string(4096, '\\') + "/cOmMoN;ignored";
    return is(alias, 0, 30) && is(alias, 1, 97) && is("zero", -1, 31) &&
        is("one", 0, 98) && is("one", 1, 98) && is("dup", 0, 99) && is("dup", 1, 100) &&
        is(std::string("x\0y", 3), 1, 101) && !disc::find("d/u/p") &&
        disc::g_index1.size() == 2; // only COMMON and DUP have alternate records
}

// Exercise the real optical retained-source factory and the same staging
// lane AT uses. A blocked host read cannot publish bytes or reuse its credit.
static bool retained_sector_staging() {
    namespace disc = ps2::disc;
    namespace cdvd = ps2::iop::kernel::cdvd;
    using ps2::iop::kernel::Job;
    using namespace ps2::iop::kernel;
    const auto sector = disc::kSector;
    std::vector<std::uint8_t> image(32 * sector, 0x4d);
    auto *pvd = image.data() + 16 * sector;
    std::memset(pvd, 0, sector);
    std::memcpy(pvd, "\x01" "CD001\x01", 7);
    pvd[80] = 32;
    pvd[158] = 20;
    std::memset(image.data() + 20 * sector, 0, sector);

    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered{}, release{};
        unsigned calls{};
    };
    auto gate = std::make_shared<Gate>();
    const auto owner = std::this_thread::get_id();
    auto reader = [image, gate, owner](std::uint64_t at, void *out, std::size_t n) -> std::size_t {
        if (at + n > image.size()) return 0;
        if (at == 24 * disc::kSector) {
            std::unique_lock lock(gate->mutex);
            ++gate->calls;
            gate->entered = std::this_thread::get_id() != owner;
            gate->cv.notify_all();
            if (!gate->entered || !gate->cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate->release; }))
                throw std::runtime_error("expected gated host worker");
            n -= 17; // same zero fill as the optical synchronous reader
        }
        std::memcpy(out, image.data() + at, n);
        return n;
    };
    if (!disc::open("generic", image.size(), reader) || disc::prepare_sector_read(24, 2).read) return false;
    if (!disc::open_retained("retained", image.size(), reader)) return false;
    const Job request{kJobCdStream, 24, 2, 0x10000, 47}; // d is a stream ticket
    const Job other{kJobCdRead, 26, 1, 0x20000};
    const auto entered = [&] {
        std::unique_lock lock(gate->mutex);
        return gate->cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate->entered; });
    };
    const auto release = [&] {
        std::lock_guard lock(gate->mutex);
        gate->release = true;
        gate->cv.notify_all();
    };
    {
        cdvd::ReadAhead<cdvd::OpticalHost> ahead;
        ahead.begin(request);
        bool ok = entered();
        ahead.begin(other);
        ok = ok && ahead.matches(request) && !ahead.matches(other);
        release();
        auto data = ahead.take(request);
        if (!ok || !data || gate->calls != 1) return false;
        for (auto i = std::size_t{0}; i < 2 * sector; ++i)
            if (data[i] != (i < 2 * sector - 17 ? 0x4d : 0)) return false;
    }

    // Discard a pending ticket before a seek/stop. The worker must still
    // own its one credit until release; a remount never rebinds its source.
    gate->entered = gate->release = false;
    {
        cdvd::ReadAhead<cdvd::OpticalHost> ahead;
        ahead.begin(request);
        bool ok = entered();
        ahead.cancel_stream();
        ahead.begin(other);
        ok = ok && !ahead.matches(request) && !ahead.matches(other);
        release();
        if (!ok || ahead.take(request) || ahead.take(other)) return false;
    }
    gate->entered = gate->release = false;
    {
        cdvd::ReadAhead<cdvd::OpticalHost> ahead;
        ahead.begin(request);
        bool ok = entered();
        const auto old = disc::prepare_sector_read(24, 2);
        // Keep the worker blocked while the owner publishes another mount.
        ok = ok && disc::open_retained("remounted", image.size(), reader) &&
             !disc::native_read_current(old.mount) && !ahead.take(request);
        release();
        if (!ok) return false;
    }
    return true;
}

static bool positioned_media_file() {
    namespace fs = std::filesystem;
    namespace disc = ps2::disc;
    constexpr std::size_t stripe = 4096, count = 64;
    std::vector<std::uint8_t> expected(stripe * count);
    for (std::size_t i = 0; i < expected.size(); ++i)
        expected[i] = static_cast<std::uint8_t>(i * 13 + i / 103 + i / stripe);
    const auto root = fs::temp_directory_path() / ("tkte-positioned-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return false;
    struct Cleanup {
        fs::path root;
        ~Cleanup() { std::error_code ec; fs::remove_all(root, ec); }
    } cleanup{root};
    const auto path = root / "volume.bin";
#ifndef _WIN32
    // A sparse fixture crosses the 32-bit offset boundary without creating
    // gigabytes of physical test data. Windows runs the same concurrency
    // checks with a regular-size file (no sparse-volume assumption).
    constexpr std::uint64_t tail_offset = (std::uint64_t{1} << 32) + 2 * stripe;
#else
    constexpr std::uint64_t tail_offset = stripe * count;
#endif
    std::vector<std::uint8_t> tail(stripe, 0x7d);
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(expected.data()), expected.size());
        out.seekp(static_cast<std::streamoff>(tail_offset));
        out.write(reinterpret_cast<const char *>(tail.data()), tail.size());
        out.close();
        if (!out) return false;
    }
    const disc::detail::ImageFile image(ps2::os::utf8(path));
    if (image.size() != tail_offset + tail.size()) return false;
    // The same opened handle serves concurrently positioned reads without a
    // shared seek cursor. Patterns identify each source stripe distinctly.
    std::atomic<bool> go{false}, ok{true};
    const auto reader = [&](unsigned id) {
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        std::array<std::uint8_t, stripe> out{};
        for (unsigned i = 0; i < 2048; ++i) {
            const auto offset = ((i * 23 + id * 17) % count) * stripe;
            if (image.read(offset, out.data(), out.size()) != out.size() ||
                !std::equal(out.begin(), out.end(), expected.begin() + offset)) {
                ok.store(false, std::memory_order_relaxed);
                return;
            }
        }
    };
    std::thread a(reader, 0), b(reader, 1);
    go.store(true, std::memory_order_release);
    a.join();
    b.join();
    if (!ok) return false;
    std::array<std::uint8_t, stripe> out{};
    if (image.read(tail_offset, out.data(), out.size()) != out.size() ||
        !std::equal(out.begin(), out.end(), tail.begin())) return false;
    std::array<std::uint8_t, 64> short_out{};
    short_out.fill(0xc5);
    if (image.read(tail_offset + stripe - 17, short_out.data(), short_out.size()) != 17 ||
        !std::all_of(short_out.begin(), short_out.begin() + 17, [](auto v) { return v == 0x7d; }) ||
        !std::all_of(short_out.begin() + 17, short_out.end(), [](auto v) { return v == 0xc5; })) return false;

#ifndef _WIN32
    // Keep the original open inode across namespace replacement. If it is
    // then truncated, the optical reader reports only the available prefix;
    // CDVD owns zero fill. No reopening the current path or stale bytes.
    const auto old = root / "previous.bin";
    fs::rename(path, old);
    {
        std::ofstream replacement(path, std::ios::binary);
        replacement.write("wrong", 5);
    }
    if (image.read(0, out.data(), out.size()) != out.size() ||
        !std::equal(out.begin(), out.end(), expected.begin())) return false;
    fs::resize_file(old, 19);
    short_out.fill(0xc5);
    if (image.read(0, short_out.data(), short_out.size()) != 19 ||
        !std::equal(short_out.begin(), short_out.begin() + 19, expected.begin()) ||
        !std::all_of(short_out.begin() + 19, short_out.end(), [](auto v) { return v == 0xc5; })) return false;
#endif
    return true;
}

int main() {
    namespace disc = ps2::disc;
    constexpr auto sector = disc::kSector;
    std::vector<std::uint8_t> image(24 * sector);
    auto *pvd = image.data() + 16 * sector;
    std::memcpy(pvd, "\x01" "CD001\x01", 7);
    pvd[80] = 24;
    pvd[158] = 20;
    // Two 34-byte records fit in a sector, but only one fits the declared
    // directory. The final byte of B belongs to the sector's padding.
    pvd[166] = 67;
    for (unsigned i = 0; i < 2; ++i) {
        auto *record = image.data() + 20 * sector + 34 * i;
        record[0] = 34;
        record[2] = 21;
        record[10] = 2;
        record[32] = 1;
        record[33] = static_cast<std::uint8_t>('A' + i);
    }
    image[21 * sector] = 42;
    image[22 * sector - 1] = 99;
    bool truncate = false;
    const auto read = [&](std::uint64_t at, void *target, std::size_t count) -> std::size_t {
        if (at >= image.size() || count > image.size() - at) return 0;
        if (truncate && at == 21 * sector && count) --count;
        std::memcpy(target, image.data() + at, count);
        return count;
    };
    if (!disc::open("partial-directory", image.size(), read)) return 1;
    if (!disc::find("cdrom0:\\a;1") || disc::find("B")) return 2;
    pvd[166] = 68;
    if (!disc::open("exact-directory", image.size(), read) || !disc::find("B")) return 3;

    std::vector<std::uint8_t> out;
    if (!disc::read_file("A", 2, out) || out != std::vector<std::uint8_t>{42, 0}) return 4;
    if (disc::read_file("A", 1, out) || !out.empty()) return 5;
    truncate = true;
    if (disc::read_file("A", 2, out) || !out.empty()) return 6;

    // A nested sector transfer must not overwrite the outer sink's live span.
    bool outer_ok = false, inner_ok = false;
    disc::read_sectors(21, 1, [&](auto, const auto *outer, auto size) {
        disc::read_sectors(16, 1, [&](auto, const auto *inner, auto n) {
            inner_ok = n == sector && inner[0] == 1;
        });
        outer_ok = size == sector && outer[0] == 42 && outer[sector - 1] == 0;
    });
    if (!outer_ok || !inner_ok) return 7;
    if (!layer_keys()) return 8;
    if (!retained_sector_staging()) return 9;
    if (!positioned_media_file()) return 10;
}
