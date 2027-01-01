#include "disc/optical.inl"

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
}
