#pragma once
#include "ps2/os.hpp"
#include "window/audio_state.hpp"
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>

namespace host_options {
inline constexpr char usage[] =
    "              [--audio-clock] [--audio-owner-trace] [--audio-device NAME] [--background-audio play|mute]\n"
    "              [--audio-mode adaptive|direct] [--audio-buffer 256|512|1024|2048] [--master-volume 0..100]\n"
    "              [--window --frames N --frame-timing PROFILE_FILE.txt [--hitch-ms 40..1000]]\n";

template <class Number>
bool read_decimal(std::string_view text, Number &number) {
    const auto end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, number);
    return error == std::errc{} && next == end;
}

// Parse only explicit runner flags. An embedded launcher may already have
// resolved an entire profile into the environment before entering the host.
class Options {
    std::set<std::string_view> seen;
    std::string timing;
    std::uint64_t hitch{};
public:
    bool read(int &i, int argc, const char *const *argv, std::uint64_t &frames) {
        using ps2::os::set_env;
        const std::string_view option = argv[i];
        if (!seen.insert(option).second) return false;
        if (option == "--audio-clock") return set_env("PS2_AUDIO_CLOCK", "1");
        if (option == "--audio-owner-trace") return set_env("PS2_AUDIO_OWNER_TRACE", "1");
        if (++i >= argc) return false;
        if (option == "--frames") return read_decimal(argv[i], frames);
        const std::string value = argv[i];
        if (option == "--audio-device")
            return ps2sound::valid_output_request(value) && set_env("PS2_AUDIO_DEVICE", value);
        if (option == "--background-audio")
            return (value == "play" || value == "mute") && set_env("PS2_AUDIO_BACKGROUND", value);
        if (option == "--audio-mode") {
            if (value != "adaptive" && value != "direct") return false;
            return set_env("PS2_AUDIO_STRETCH", value == "direct" ? "0" : "1") &&
                   set_env("PS2_NO_BEEP", value == "direct" ? "1" : "0");
        }
        if (option == "--audio-buffer")
            return host_window::audio_buffer_frames(value, 0) && set_env("PS2_AUDIO_BUFFER", value);
        if (option == "--master-volume") {
            std::uint64_t percent{};
            return value.size() <= 3 && read_decimal(value, percent) && percent <= 100 &&
                   set_env("PS2_MASTER_VOLUME", value);
        }
        if (option == "--frame-timing") {
            timing = value;
            return !timing.empty();
        }
        if (option == "--hitch-ms")
            return read_decimal(value, hitch) && hitch >= 40 && hitch <= 1000;
        return false;
    }

    // Resolve only after all arguments, including the adapter's profile path.
    // FrameLog opens the file with exclusive creation at the actual write.
    bool apply_timing(const std::filesystem::path &profile, bool window,
                      std::uint64_t frames, bool capturing) const {
        namespace fs = std::filesystem;
        if (timing.empty()) return hitch == 0;
        if (!window || !frames || capturing || (hitch && (frames < 2 || frames > 36000))) return false;
        const auto root = profile.lexically_normal();
        const auto file = (root / ps2::os::path(timing)).lexically_normal();
        const auto relative = file.lexically_relative(root);
        if (relative.empty() || *relative.begin() == ".." ||
            relative.native().find(':') != fs::path::string_type::npos) return false;
        auto extension = ps2::os::utf8(file.extension());
        for (auto &ch : extension) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        std::error_code ec;
        if (extension != ".txt" || !ps2::os::path_without_links(file) ||
            !fs::is_directory(file.parent_path(), ec) || fs::exists(file, ec) || ec) return false;
        return ps2::os::set_env("PS2_FRAME_LOG", ps2::os::utf8(file)) &&
               (!hitch || ps2::os::set_env("PS2_HITCH_LOG", std::to_string(hitch)));
    }
};
}
