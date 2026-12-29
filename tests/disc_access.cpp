#include "disc/optical.inl"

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
}
