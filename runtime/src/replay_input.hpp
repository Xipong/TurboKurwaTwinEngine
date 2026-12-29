#pragma once

#include "ps2/sio2_ports.hpp"
#include "replay_terms.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <deque>
#include <istream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ps2::quick {

static_assert(kCheckEvery == 15 && kSlices == 64);
inline constexpr char kInputVersion[] = "ps2-inputs 2";
inline constexpr char kCheckHeader[] = "check-every 15 slices 64";

inline void append_pad_line(std::string &text, int port, std::uint64_t frame, const iop::sio2::Sample &pad) {
    char line[96];
    std::snprintf(line, sizeof line, "p%d %llu %04X %u %u %u %u %u %u %d %u %u\n", port,
                  static_cast<unsigned long long>(frame), unsigned(pad.buttons), unsigned(pad.axes[0]),
                  unsigned(pad.axes[1]), unsigned(pad.axes[2]), unsigned(pad.axes[3]), unsigned(pad.l2),
                  unsigned(pad.r2), pad.connected ? 1 : 0, unsigned(pad.cross), unsigned(pad.square));
    text += line;
}

struct ReplayInput {
    std::uint64_t began{}, end{}, rtc{};
    bool power_on{};
    std::string boot_mode;
    std::map<std::uint64_t, std::vector<std::pair<int, iop::sio2::Sample>>> pads;
    std::map<std::uint64_t, std::uint32_t> checks;
    std::deque<std::pair<std::uint64_t, std::uint64_t>> misses;

    unsigned sample_ports(std::uint64_t frame, PadSample (&result)[2]) const {
        unsigned mask = 0;
        // A sparse recording may omit either port at the start. Inherit
        // neither the checkpoint's last tick nor physical input on the host.
        if (frame == began + 1) {
            result[0] = PadSample{.connected = true};
            result[1] = {};
            mask = 3;
        }
        if (const auto it = pads.find(frame); it != pads.end())
            for (const auto &[port, pad] : it->second) {
                result[port] = pad;
                mask |= 1u << port;
            }
        return mask;
    }
};

namespace replay_text {

inline std::string_view token(std::string_view &line) {
    const auto at = line.find(' ');
    const auto part = line.substr(0, at);
    line.remove_prefix(at == line.npos ? line.size() : at + 1);
    return part;
}

inline bool number(std::string_view field, auto &value, int base = 10) {
    if (field.empty()) return false;
    const auto end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, value, base);
    return result.ec == std::errc{} && result.ptr == end;
}

inline bool timestamp(std::string_view value) {
    if (value.size() != 19 || value[4] != '-' || value[7] != '-' || value[10] != '_' ||
        value[13] != '-' || value[16] != '-') return false;
    unsigned y, m, d, h, min, sec;
    return number(value.substr(0, 4), y) && number(value.substr(5, 2), m) && number(value.substr(8, 2), d) &&
           number(value.substr(11, 2), h) && number(value.substr(14, 2), min) && number(value.substr(17), sec) &&
           (std::chrono::year(int(y)) / m / d).ok() && h < 24 && min < 60 && sec < 60;
}

inline bool metadata(std::string_view key, std::string_view value, ReplayInput &r) {
    if (key == "pal") return value == "0" || value == "1";
    if (key == "disc-program") return value == "1";
    if (key == "card") return value == "none" || value == "file" || value == "state";
    if (key == "recorded") return timestamp(value);
    if (key == "rtc") return number(value, r.rtc);
    if (key == "boot-mode") {
        if (value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != value.npos) return false;
        r.boot_mode = value;
        return true;
    }
    if (key == "start") {
        if (value == "power-on frame 0") {
            r.power_on = true;
            return true;
        }
        const auto at = value.rfind(" frame ");
        return value.starts_with("state ") && at != value.npos && at > 6 &&
               number(value.substr(at + 7), r.began) && r.began != UINT64_MAX;
    }
    // Paths can contain spaces. They describe the original run and never
    // replace paths chosen by the current player.
    return key == "game-data" || key == "program" || key == "game-dir" || key == "disc";
}

inline bool pad_line(std::string_view fields, iop::sio2::Sample &pad) {
    if (!number(token(fields), pad.buttons, 16)) return false;
    for (auto &axis : pad.axes)
        if (!number(token(fields), axis)) return false;
    if (!number(token(fields), pad.l2) || !number(token(fields), pad.r2)) return false;
    const auto connected = token(fields);
    if (connected != "0" && connected != "1") return false;
    pad.connected = connected == "1";
    return number(token(fields), pad.cross) && number(fields, pad.square);
}

// A seekable ReplayJournal reserves an eight-byte field before publishing
// the checkpoint tag. During a write only a prefix may have become hex.
inline bool pending_marker(std::string_view field) {
    if (field.size() != 8) return false;
    const auto tail = field.find_first_not_of("0123456789abcdef");
    return tail == field.npos || field.find_first_not_of('-', tail) == field.npos;
}

} // namespace replay_text

// Parse into a new timeline. A rejected file must leave the live pad latch,
// RTC and disk-poll schedule untouched.
inline bool read_playback(std::istream &input, ReplayInput &destination) {
    using namespace replay_text;
    std::string line;
    const auto read_line = [&] {
        if (!std::getline(input, line)) return false;
        if (!input.eof() && line.ends_with('\r')) line.pop_back();
        return true;
    };
    if (!read_line() || line != kInputVersion || !read_line() || line != kCheckHeader) return false;

    ReplayInput r;
    std::vector<std::string> headers;
    bool started = false, ended = false;
    std::uint64_t last_checkpoint{};
    while (read_line()) {
        if (ended || line.empty() || line.back() == ' ' || line.find_first_of("\r\t\0", 0, 3) != line.npos)
            return false;
        std::string_view fields(line);
        const auto kind = token(fields);
        if (fields.empty() || fields.front() == ' ') return false;
        if (kind == "io-wait") {
            std::uint64_t first, last;
            if (!number(token(fields), first) || !number(fields, last) ||
                !first || first > last || (!r.misses.empty() && first <= r.misses.back().second)) return false;
            r.misses.emplace_back(first, last);
            started = true;
            continue;
        }
        if (kind != "p1" && kind != "p2" && kind != "h" && kind != "e") {
            if (started || !metadata(kind, fields, r) ||
                std::find(headers.begin(), headers.end(), kind) != headers.end()) return false;
            headers.emplace_back(kind);
            continue;
        }
        started = true;
        std::uint64_t frame;
        if (!number(token(fields), frame) || frame < r.began || frame < r.end) return false;
        r.end = frame;
        if (kind == "p1" || kind == "p2") {
            iop::sio2::Sample sample;
            if ((last_checkpoint && frame == last_checkpoint) || !pad_line(fields, sample)) return false;
            auto &frame_pads = r.pads[frame];
            const int port = kind[1] - '1';
            if (std::any_of(frame_pads.begin(), frame_pads.end(), [port](const auto &p) { return p.first == port; }))
                return false;
            frame_pads.emplace_back(port, sample);
        } else if (kind == "e" && fields.empty()) {
            ended = true;
        } else {
            if (frame <= r.began || frame <= last_checkpoint || frame % kCheckEvery || fields.size() != 8)
                return false;
            last_checkpoint = frame;
            if (kind == "e") {
                if (!pending_marker(fields)) return false;
            } else {
                std::uint32_t hash;
                if (!number(fields, hash, 16)) return false;
                r.checks.emplace(frame, hash);
            }
        }
    }
    // A live report or an interrupted run can end at its last complete line.
    if (!input.eof() || input.bad() || r.pads.empty() || (!r.boot_mode.empty() && !r.power_on)) return false;
    destination = std::move(r);
    return true;
}

} // namespace ps2::quick
