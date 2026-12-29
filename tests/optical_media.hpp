#pragma once

#include "iop_media.hpp"
#include "optical_disc_fixture.hpp"
#include "disc/volumes.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>

namespace iop_media {

inline void volume_transfer() {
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
    check(disc::detail::open_media(ps2::os::utf8(root), layout, image.size()) &&
          disc::is_native_data(), "the two installed volumes mount as one medium");
    installed_read(24, bytes);
    // Release retained file handles before cleanup, including on Windows.
    check(optical_fixture::open_image(image, "remounted.iso") && !disc::is_native_data(),
          "remounting the same bytes as an image restores optical timing");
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
    check(!ps2::disc::is_native_data(), "image reads use an optical deadline");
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
