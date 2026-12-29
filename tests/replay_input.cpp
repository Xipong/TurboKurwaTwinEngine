#include "replay_input.hpp"

#include <cstdlib>
#include <source_location>
#include <sstream>

namespace {
using namespace ps2::quick;

void check(bool valid, std::source_location where = std::source_location::current()) {
    if (valid) return;
    std::fprintf(stderr, "%s:%u: invalid replay result\n", where.file_name(), where.line());
    std::abort();
}

const std::string header = "ps2-inputs 2\ncheck-every 15 slices 64\n";
const std::string pad = "p1 1 C000 0 128 211 255 3 127 1 73 91\n";

bool load(const std::string &text, ReplayInput &result) {
    std::istringstream input(text);
    return read_playback(input, result);
}

void reject(const std::string &text) {
    ReplayInput original;
    original.rtc = 71;
    original.boot_mode = "live";
    if (load(text, original)) {
        std::fprintf(stderr, "unexpectedly accepted recording: %s\n", text.c_str());
        std::abort();
    }
    check(original.pads.empty() && original.misses.empty() && original.checks.empty() && original.rtc == 71);
    check(original.boot_mode == "live" && !original.power_on);
}

void recording() {
    std::string encoded;
    ps2::iop::sio2::Sample sample{.buttons = 0xc000, .axes = {0, 128, 211, 255},
                                 .l2 = 3, .r2 = 127, .cross = 73, .square = 91, .connected = true};
    append_pad_line(encoded, 1, 1, sample);
    check(encoded == pad);
    append_pad_line(encoded, 2, 1, {});
    ReplayInput result;
    check(load(header + "pal 0\ngame-data a path\nstart power-on frame 0\nboot-mode test-mode-1\nrecorded 2024-02-29_23-59-59\n"
               "rtc 4294967296\ncard none\n" + encoded + "io-wait 1 2\nio-wait 4 4\nh 15 0badbeef\ne 16\n", result));
    check(result.pads.at(1).size() == 2 && result.pads.at(1)[0].second == sample);
    check(result.pads.at(1)[1].first == 1 && !result.pads.at(1)[1].second.connected);
    check(result.rtc == 4294967296ull && result.misses.size() == 2 && result.misses.front().second == 2);
    check(result.checks.at(15) == 0x0badbeefu && result.end == 16);
    check(result.power_on && result.boot_mode == "test-mode-1");
    check(load("ps2-inputs 2\r\ncheck-every 15 slices 64\r\nprogram C:/my game/boot.elf\r\ndisc-program 1\r\n"
               "game-dir test\r\ndisc test.iso\r\nstart state slot one.state frame 19\r\ncard state\r\n"
               "p2 20 FFFF 128 128 128 128 255 255 0 255 255\r\nh 30 ffffffff\r\n", result));
    check(result.began == 19 && result.end == 30 && result.checks.at(30) == UINT32_MAX);
    check(!result.power_on && result.boot_mode.empty());
    check(result.pads.size() == 1 && !result.rtc && result.misses.empty());
    // ReplayJournal can be captured between a reservation and publication.
    check(load(header + pad + "e 15 --------\ne 30 --------\ne 33\n", result));
    check(result.end == 33 && result.checks.empty());
    check(load(header + pad + "e 15 0123----\n", result));
    check(load(header + pad + "e 15 0123dead\n", result));
}

void sparse_ports() {
    ReplayInput replay;
    check(load(header + "start state test.state frame 19\n"
               "p2 21 4000 128 128 128 128 255 255 1 43 255\ne 22\n", replay));
    const ps2::PadSample pressed{.buttons = 0x20, .connected = true};
    ps2::PadSample pads[]{pressed, pressed};
    check(replay.sample_ports(20, pads) == 3);
    check(pads[0] == ps2::PadSample{.connected = true} && pads[1] == ps2::PadSample{});
    check(replay.sample_ports(21, pads) == 2 && pads[1].pressure(6) == 43);
    check(replay.sample_ports(22, pads) == 0);
}

void malformed() {
    for (const char *prefix : {
        "ps2-inputs 1\ncheck-every 15 slices 64\n", "ps2-inputs 20\ncheck-every 15 slices 64\n",
        "ps2-inputs 2\n", "ps2-inputs 2\ncheck-every 15 slices 32\n",
        "ps2-inputs 2\ncheck-every 60 slices 64\n", "ps2-inputs 2\nh 15 01234567\ncheck-every 15 slices 64\n"})
        reject(prefix + pad);
    for (const char *meta : {
        "pace 1", "pace 0", "pace\t1", "unknown 7", "check-every 15 slices 64", "pal 2", "disc-program -1",
        "rtc 1\nrtc 2", "rtc +1", "rtc -1", "rtc 18446744073709551616", "rtc 12x", "recorded 2025-02-29_20-00-00",
        "start power-on frame 1", "start state file frame -1", "start state file frame 2 trailing", "card state extra",
        "boot-mode test", "start state file frame 0\nboot-mode test", "boot-mode test\nstart state file frame 0",
        "start power-on frame 0\nboot-mode test\nboot-mode test", "start power-on frame 0\nboot-mode test extra",
        "io-wait -1 4", "io-wait 1 18446744073709551616", "io-wait 1 2\nio-wait 2 3", "io-wait 1 2 tail"})
        reject(header + meta + '\n' + pad);
    for (const char *tail : {
        "h 15 123456789", "h -15 ffffffff", "h 15 ffffffff tail", "h 16 ffffffff", "h 15 ffffffff\nh 15 00000000",
        "e -1", "e 1 trailing", "e 15 ---dead-", "e 15 1234567z", "e 1\ne 1", "e 1\np2 2 0000 1 2 3 4 5 6 1 7 8",
        "h 15 00000000\np1 14 0000 1 2 3 4 5 6 1 7 8", "rtc 1", "pace 1"})
        reject(header + pad + tail + '\n');
    reject(header + pad + pad);
    reject(header + "p1 1 0000 1 2 3 4 5 6 1\n");
    reject(header + pad.substr(0, pad.size() - 1) + " extra\n");
    reject(header + pad.substr(0, pad.size() - 1) + '\0' + " extra\n");
    for (auto [old, replacement] : {std::pair{"p1", "p3"}, {"p1", "p01"}, {" 1 C", " 18446744073709551616 C"},
             {"C000", "10000"}, {"C000", "-1"}, {" 0 ", " -1 "}, {"128", "256"}, {"211", "211x"},
             {"255", "257"}, {" 3 ", " +3 "}, {"127", "256"}, {" 1 73", " 2 73"},
             {"73", "-1"}, {"91", "256"}, {"91", "9 "}}) {
        auto changed = pad;
        changed.replace(changed.find(old), std::string_view(old).size(), replacement);
        reject(header + changed);
    }
}
} // namespace

int main() {
    recording();
    sparse_ports();
    malformed();
}
