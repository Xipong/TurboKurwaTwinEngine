#pragma once

#include "iop_media.hpp"
#include "optical_disc_fixture.hpp"
#include "disc/volumes.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace iop_media {

inline void cold_stream() {
    namespace disc = ps2::disc;
    constexpr auto sector = disc::kSector;
    const auto image = optical_fixture::image(20, sector);
    static bool ready;
    static unsigned reads;
    ready = false;
    reads = 0;
    const auto reader = [image](std::uint64_t at, void *out, std::size_t n) {
        if (at >= 24 * sector) {
            ++reads;
            std::memset(out, static_cast<int>(at / sector), n);
        } else std::memcpy(out, image.data() + at, n);
        return n;
    };
    check(disc::open("cold.iso", image.size(), reader, [](std::uint64_t, std::size_t) { return ready; }),
          "mount cold media for direct streaming");
    constexpr std::uint32_t dst = 0x120000;
    iop::set_ram32(dst, file_rpc::kSentinel);
    static std::vector<bool> decisions;
    decisions.clear();
    disc::observe_read_poll = [](bool value) { decisions.push_back(value); return value; };
    call("cdvdman", 59, {24});
    iop::run(kernel::usec_to_cycles(650) * iop::kClockDivider);
    check(!call("cdvdman", 57, {1, dst, 0, 0}) && !reads && iop::ram32(dst) == file_rpc::kSentinel,
          "poll does not fetch or advance when backing bytes are late");
    ready = true;
    check(call("cdvdman", 57, {1, dst, 0, 0}) == 1 && reads == 1 && iop::ram32(dst) == 0x18181818u,
          "the first ready poll receives the original sector");
    check(decisions == std::vector<bool>{false, true}, "only publication polls reach the recording");

    // Reverse the host readiness on replay. The synchronous reader can
    // fetch a cold sector when the recorded completion becomes due.
    static unsigned cursor;
    cursor = 0;
    disc::observe_read_poll = [](bool) { return cursor < decisions.size() && decisions[cursor++]; };
    iop::set_ram32(dst, file_rpc::kSentinel);
    call("cdvdman", 59, {24});
    iop::run(kernel::usec_to_cycles(650) * iop::kClockDivider);
    check(!call("cdvdman", 57, {1, dst, 0, 0}) && reads == 1 && iop::ram32(dst) == file_rpc::kSentinel,
          "warm optical delivery waits for the recorded poll");
    ready = false;
    check(call("cdvdman", 57, {1, dst, 0, 0}) == 1 && reads == 2 && iop::ram32(dst) == 0x18181818u && cursor == 2,
          "cold backing data joins on the recorded poll");
    disc::observe_read_poll = nullptr;
    call("cdvdman", 61, {});
}

// Real CDVD admission/completion, with the retained optical reader
// deliberately blocked until after the guest issued its read. The worker
// starts early, but the original emulated deadline and replay poll survive.
inline void retained_scheduled_read() {
    namespace disc = ps2::disc;
    const auto bytes = payload();
    auto image = optical_fixture::image(20, disc::kSector);
    std::copy(bytes.begin(), bytes.end(), image.begin() + 24 * disc::kSector);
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
            if (gate->entered && !gate->cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate->release; }))
                throw std::runtime_error("optical worker fixture timeout");
        }
        std::memcpy(out, image.data() + at, n);
        return n;
    };
    auto probes = std::make_shared<unsigned>();
    check(disc::open_retained("retained-scheduled.iso", image.size(), reader,
          [probes](auto, auto) { ++*probes; return true; }), "mount admitted worker-safe optical source");
    static std::vector<bool> decisions;
    decisions.clear();
    disc::observe_read_poll = [](bool ready) { decisions.push_back(ready); return ready; };
    constexpr std::uint32_t dst = 0x10000;
    std::memset(iop::g_ram + dst, 0, bytes.size());
    check(call("cdvdman", 6, {24, 2, dst}) == 1, "admit retained optical read");
    bool early = false;
    {
        std::unique_lock lock(gate->mutex);
        early = gate->cv.wait_for(lock, std::chrono::seconds(3), [&] { return gate->entered; });
        check(early && *probes == 1 && decisions.empty() && !iop::ram32(dst),
              "host bytes start early without guest stores or journal polls");
        gate->release = true;
        gate->cv.notify_all();
    }
    const auto ticks = kernel::usec_to_cycles(900);
    iop::run(ticks * iop::kClockDivider);
    check(call("cdvdman", 28, {}) == 6 && !iop::ram32(dst) && decisions.empty(),
          "retained data waits until original completion dispatch");
    iop::run(iop::kClockDivider);
    check(call("cdvdman", 28, {}) == 0x0A &&
          std::equal(bytes.begin(), bytes.end(), iop::g_ram + dst) &&
          *probes == 2 && decisions == std::vector<bool>{true},
          "exact optical deadline, probe count and journal poll retained");
    {
        std::lock_guard lock(gate->mutex);
        check(gate->calls == 1, "publication consumes staged bytes without a second read");
    }
    disc::observe_read_poll = nullptr;
}

inline void volume_transfer() {
    cold_stream();
    retained_scheduled_read();
    namespace fs = std::filesystem;
    namespace disc = ps2::disc;
    const auto bytes = payload();
    auto image = optical_fixture::image(20, disc::kSector);
    constexpr auto split = 25 * disc::kSector;
    std::copy(bytes.begin(), bytes.end(), image.begin() + 24 * disc::kSector);
    constexpr disc::detail::Volume layout[]{{"first.bin", 0}, {"second.bin", split}};
    const auto root = fs::temp_directory_path() / ("ps2-media-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) throw std::runtime_error("cannot create volume fixture");
    struct Cleanup {
        fs::path directory;
        ~Cleanup() {
            std::error_code error;
            fs::remove(directory / "first.bin", error);
            fs::remove(directory / "second.bin", error);
            fs::remove(directory, error);
        }
    } cleanup{root};
    const auto save = [&](const char *name, std::size_t begin, std::size_t end) {
        std::ofstream out(root / name, std::ios::binary);
        out.write(reinterpret_cast<const char *>(image.data() + begin), end - begin);
        out.close();
        if (!out) throw std::runtime_error("cannot write volume fixture");
    };
    save(layout[0].name, 0, split);
    save(layout[1].name, split, image.size());
    check(disc::detail::open_media(ps2::os::utf8(root), layout, image.size()),
          "the two volumes mount as one optical medium");
    // Seek once, including when the transfer crosses the host file boundary.
    const auto ticks = iop::kernel::usec_to_cycles(900);
    read_pair(24, bytes, ticks);
    // A remount also releases both file handles on Windows.
    check(optical_fixture::open_image(image, "remounted.iso"), "remount the same bytes as a single image");
    read_pair(24, bytes, ticks);
}

inline void optical_transfer() {
    // ---- cdvdman #44 sceCdGetReadPos ----
    constexpr std::uint32_t kSectors = 64;
    std::vector<std::uint8_t> disc_image(kSectors * ps2::disc::kSector, 0x5E);
    // A reader is accepted only after the ISO volume descriptor is checked.
    // Keep an empty root directory and a distinctive payload elsewhere.
    auto *pvd = disc_image.data() + 16 * ps2::disc::kSector;
    std::memset(pvd, 0, ps2::disc::kSector);
    std::memcpy(pvd, "\x01" "CD001\x01", 7);
    std::memcpy(pvd + 80, &kSectors, sizeof kSectors);
    pvd[158] = 20;
    std::memset(disc_image.data() + 20 * ps2::disc::kSector, 0, ps2::disc::kSector);
    check(optical_fixture::open_image(disc_image, "iop-media.iso"), "synthetic disc is mounted");
    check(call("cdvdman", 44, {}) == 0, "#44 is 0 when no read runs");
    check(call("cdvdman", 6, {0, kSectors, 0x10000, 0}) == 1, "sceCdRead of 64 sectors starts");
    check(call("cdvdman", 44, {}) == 0, "#44 is 0 at the very start of a read");
    std::uint32_t first = 0, second = 0;
    for (int i = 0; i < 400 && !first && call("cdvdman", 28, {}) != 0x0Au; ++i) { iop::run(100'000); first = call("cdvdman", 44, {}); }
    check(first > 0 && first < kSectors * ps2::disc::kSector && first % ps2::disc::kSector == 0, "#44 counts whole sectors while the read runs");
    if (call("cdvdman", 28, {}) != 0x0Au) iop::run(500'000);
    second = call("cdvdman", 44, {});
    check(call("cdvdman", 28, {}) == 0x0Au || second > first, "#44 grows while the read goes on");
    check(second < kSectors * ps2::disc::kSector, "#44 stays below the whole read while it runs");
    // Loading must rewind both the drive and the elapsed portion of the
    // scheduled transfer, even after the future timeline finished it.
    ps2::state::Writer snapshot;
    iop::state(snapshot);
    iop::run(20'000'000);
    check(call("cdvdman", 28, {}) == 0x0Au && call("cdvdman", 44, {}) == 0,
          "future timeline finishes the request before rewind");
    ps2::state::Reader restore(snapshot.out.data(), snapshot.out.size());
    iop::state(restore);
    restore.require_end();
    check(call("cdvdman", 28, {}) == 0x06u && second > 0 && call("cdvdman", 44, {}) == second,
          "restored drive is busy at the saved progress, not the later timeline");
    for (int i = 0; i < 200 && call("cdvdman", 28, {}) != 0x0Au; ++i) iop::run(1'000'000);
    check(call("cdvdman", 28, {}) == 0x0Au, "the read finishes");
    check(call("cdvdman", 44, {}) == 0, "#44 is 0 again when the read is over");
    check(std::equal(disc_image.begin(), disc_image.end(), iop::g_ram + 0x10000), "all requested sectors arrived");
}
} // namespace iop_media
