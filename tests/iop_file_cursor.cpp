#include "iop/file_cursor.hpp"
#include "disc/boot_config.hpp"

#include <string_view>

using namespace ps2::iop::io;

int main() {
    constexpr auto us = rom_version('A');
    constexpr auto jp = rom_version('J');
    static_assert(std::string_view(us.data(), us.size()) == "0220AC20060210\n");
    static_assert(std::string_view(jp.data(), jp.size()) == "0220JC20060210\n");

    // A name without a device and a name in a subdirectory are valid BOOT2
    // values. A comment or another key containing BOOT2 is not an assignment.
    using ps2::disc::config::region;
    using namespace std::string_view_literals;
    static_assert(region("BOOT2 = SLUS_000.01;1", 'E') == 'A');
    static_assert(region("\xEF\xBB\xBF\tboot2 = cdrom0:\\bin\\slps_000.01;1\r\n", 'E') == 'J');
    static_assert(region("NOBOOT2=cdrom0:\\SLUS_1\nBOOT2=CDROM0:/scka_2", 'E') == 'K');
    static_assert(region("BOOT2=cdrom0:\\SCAJ_1", 'E') == 'H');
    static_assert(region("BOOT2=cdrom0:\\PBPX_952.01;1", 'J') == 'A');
    static_assert(region("BOOT2=host:\\SLUS_1", 'J') == 'J');
    static_assert(region("VER = 1\0BOOT2=cdrom0:\\SLUS_1"sv, 'E') == 'E');

    // Adding the base first used to overflow on a relative GT4 seek.
    FileCursor cursor{3};
    if (cursor.seek(14, INT64_MAX, 1) != 14 || cursor.seek(14, INT64_MIN, 2) != 0) return 1;
    if (cursor.seek(14, -3, 2) != 11) return 2;
    unsigned count{};
    try {
        cursor.read_extent(14, UINT32_MAX, [&](unsigned n) { count = n; throw 1; });
        return 3;
    } catch (int) {}
    if (count != 3 || cursor.position != 11) return 4;
    if (cursor.read_extent(14, UINT32_MAX, [&](unsigned n) { count += n; }) != 3) return 5;
    if (cursor.read_extent(14, 1, [&](unsigned) { ++count; }) || count != 6) return 6;
    cursor.validate(kFirstFile, 14);
    for (const int fd : {kFirstFile - 1, kFileLimit, kFirstFile}) {
        try {
            cursor.validate(fd, fd == kFirstFile ? 13 : 14);
            return 7;
        } catch (const std::runtime_error &) {}
    }
}
