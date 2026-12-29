#include "native_snapshot.hpp"
#include "window/final_frame.hpp"
#include "ps2/frame_dump.hpp"
#include <array>
#include <chrono>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

static std::string contents(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>{input}, {});
}

// Record both ownership and order. The window can read the queued image
// only after stop(), while a graphics-owned read must finish before stop().
struct Graphics {
    std::string order;
    void invoke(auto work) {
        order += '[';
        work();
        order += ']';
    }
    void stop() { order += 'S'; }
};

static bool check_final_frame(host_window::FinalOwner owner, const char *expected) {
    for (const int initial : {0, 3}) {
        for (const bool ok : {false, true}) {
            Graphics graphics;
            int status = initial;
            host_window::finish_display(owner, graphics,
                [&] { graphics.order += 'D'; },
                [&] { graphics.order += 'R'; return ok; }, status);
            if (graphics.order != expected || status != (initial ? initial : (ok ? 0 : 1))) return false;
        }
    }
    return true;
}

int main() {
    using host_window::FinalOwner;
    if (!check_final_frame(FinalOwner::window, "SDR")) return 15;
    if (!check_final_frame(FinalOwner::graphics, "[DR]S")) return 16;
    // Both surface formats can be compacted in place without retaining alpha.
    std::array<std::uint8_t, 8> bgra{3, 2, 1, 0, 6, 5, 4, 255};
    ps2::pack_rgb(bgra.data(), bgra.data(), 2, true);
    for (unsigned i = 0; i < 6; ++i) if (bgra[i] != i + 1) return 1;

    const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = fs::absolute(fs::temp_directory_path()) / ("snapshot-" + std::to_string(id));
    if (!fs::create_directory(dir)) return 2;
    const auto path = dir / u8"frame-\u03b1.ppm";
    std::vector<std::uint32_t> one{0};
    if (ps2::write_frame_dump((dir / "missing").string(), 7, one, 1, 1)) return 17;
    const auto small = dir / "frame_00007.ppm";
    const auto large = dir / "frame_18446744073709551615.ppm";
    struct Cleanup {
        const fs::path &file, &small, &large, &dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove(file, ec);
            fs::remove(small, ec);
            fs::remove(large, ec);
            fs::remove(dir, ec);
        }
    } cleanup{path, small, large, dir};
    const auto target = ps2::os::utf8(path);
    std::uint32_t width{}, height{};
    std::string error;
    bool called = false;
    auto read = [&](auto &pixels, auto &w, auto &h) {
        called = true;
        w = h = 2;
        pixels = {0xff030201u, 0x00060504u, 0xcc090807u, 0x000c0b0au};
        return true;
    };
    using native_snapshot::capture;
    if (capture("relative.ppm", read, error, width, height) || called) return 3;
    auto failed = [](auto &, auto &, auto &) { return false; };
    if (capture(target, failed, error, width, height) || fs::exists(path)) return 4;
    auto truncated = [](auto &pixels, auto &w, auto &h) {
        w = h = 2;
        pixels.resize(3);
        return true;
    };
    if (capture(target, truncated, error, width, height) || fs::exists(path)) return 5;
    if (!capture(target, read, error, width, height) || !called || width != 2 || height != 2) return 6;

    // An existing snapshot survives a second capture of a different image.
    auto other = [](auto &pixels, auto &w, auto &h) {
        w = h = 1;
        pixels = {0u};
        return true;
    };
    if (capture(target, other, error, width, height)) return 7;
    const auto ppm = contents(path);
    if (ppm != "P6\n2 2\n255\n\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c") return 8;

    // Numbered dumps share the pixels but support re-capturing the same frame.
    const auto folder = ps2::os::utf8(dir);
    std::vector<std::uint32_t> rgba;
    read(rgba, width, height);
    if (!ps2::write_frame_dump(folder, 7, rgba, width, height) || contents(small) != ppm) return 9;
    // A 32-bit product would wrap to two and truncate the previous dump.
    rgba.resize(2);
    if (ps2::write_frame_dump(folder, 7, rgba, 0x80000001u, 2) || contents(small) != ppm) return 10;
    rgba.clear();
    if (ps2::write_frame_dump(folder, 7, rgba, 0, 1) || contents(small) != ppm) return 11;
    rgba = {0x00ff8822u};
    if (!ps2::write_frame_dump(folder, 7, rgba, 1, 1) || contents(small) != "P6\n1 1\n255\n\x22\x88\xff") return 12;
    read(rgba, width, height);
    if (!ps2::write_frame_dump(folder, UINT64_MAX, rgba, width, height) || contents(large) != ppm) return 13;
}
