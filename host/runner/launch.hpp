#pragma once

#include "ps2/machine.hpp"
#include <algorithm>
#include <cstdio>
#include "host_options.hpp"
#include <iostream>
#include <optional>

namespace host_runner {

inline int usage(const char *program, const char *specific) {
    std::fprintf(stderr,
        "usage: ps2run %s [--arg text]... [--frames n] [--pal | --ntsc] [--misses file]\n"
        "              [--memcard card.ps2] [--trace-syscalls] [--trace-io] [--trace-threads]\n"
        "              [--trace-iop] [--trace-iop-hle] [--frames-dir dir] [--frame-every n] [--frame-at n]...\n"
        "              [--press frame:button[+button][:frames]]... [--axis frame:axis:value[:frames]]...\n"
        "              [--window] [--fullscreen] [--classic | --widescreen]\n"
        "              [--save-state frame:file] [--load-state file|newest] [--quick-dir dir] [--rtc seconds]\n"
        "              [--record file] [--no-record] [--replay file [--replay-continue]]\n"
        "              %s\n%s", program, specific, host_options::usage);
    return 2;
}

inline std::optional<int> audio_command(int argc, char **argv, int (*usage)(),
                                        int (*list)(std::ostream &)) {
    if (argc < 2 || std::string_view(argv[1]) != "--list-audio-devices") return {};
    return argc == 2 ? list(std::cout) : usage();
}

struct Launch {
    Launch(ps2::MachineOptions &machine, const std::string &program) : machine(machine), args{program} {}
    ps2::MachineOptions &machine;
    std::vector<std::string> args;
    bool window = false, fullscreen = false, no_record = false;
    std::string load_path;
    std::filesystem::path data_dir;
    host_options::Options options;

    template<class ReadExtra>
    bool parse(int argc, const char *const *argv, int first_option, ReadExtra extra) {
        using host_options::read_decimal;
        for (int i = 0; i < argc; ++i) {
            const std::string a = argv[i];
            machine.command_line += (i ? " " : "") + (a.find_first_of(" \t") == std::string::npos ? a : "\"" + a + "\"");
        }
        for (int i = first_option; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--arg" && i + 1 < argc) args.push_back(argv[++i]);
            else if (a == "--ntsc" || a == "--pal") {
                machine.pal = a == "--pal";
                machine.rate_forced = true;
            }
            else if (a == "--misses" && i + 1 < argc) machine.misses_path = argv[++i];
            else if (a == "--trace-syscalls") machine.trace_syscalls = true;
            else if (a == "--widescreen") machine.widescreen = true;
            else if (a == "--classic") machine.widescreen = false;
            else if (a == "--trace-io") machine.trace_io = true;
            else if (a == "--trace-threads") machine.trace_threads = true;
            else if (a == "--quick-dir" && i + 1 < argc) {
                if (!machine.quick_dir.empty() || !argv[i+1][0]) return false;
                machine.quick_dir = argv[++i];
            }
            else if (a == "--memcard" && i + 1 < argc) machine.memcard_path = argv[++i];
            else if (a == "--trace-iop") machine.trace_iop_modules = true;
            else if (a == "--trace-iop-hle") machine.trace_iop_hle = true;
            else if (a == "--frames-dir" && i + 1 < argc) machine.frames_dir = argv[++i];
            else if (a == "--frame-at" && i + 1 < argc) {
                std::uint64_t frame = 0;
                if (!read_decimal(argv[++i], frame)) return false;
                machine.frame_capture_frames.push_back(frame);
            }
            else if (a == "--press" && i + 1 < argc) {
                ps2::Press press;
                if (!ps2::parse_press(argv[++i], press)) return false;
                machine.presses.push_back(press);
            }
            else if (a == "--axis" && i + 1 < argc) {
                ps2::AxisPress press;
                if (!ps2::parse_axis(argv[++i], press)) return false;
                machine.axis_presses.push_back(press);
            }
            else if (a == "--window") window = true;
            else if (a == "--fullscreen") window = fullscreen = true;
            else if (a == "--frame-every" && i + 1 < argc) {
                if (!read_decimal(argv[++i], machine.frame_every)) return false;
            }
            else if (a == "--save-state" && i + 1 < argc) {
                const std::string spec = argv[++i];
                const auto colon = spec.find(':');
                if (colon == std::string::npos || colon + 1 == spec.size() ||
                    !read_decimal(std::string_view(spec).substr(0, colon), machine.save_state_frame)) return false;
                machine.save_state_path = spec.substr(colon + 1);
            }
            else if (a == "--load-state" && i + 1 < argc) load_path = argv[++i];
            else if (a == "--record" && i + 1 < argc) machine.record_path = argv[++i];
            else if (a == "--no-record") no_record = true;
            else if (a == "--replay" && i + 1 < argc) machine.replay_path = argv[++i];
            else if (a == "--replay-continue") machine.replay_continue = true;
            else if (a == "--rtc" && i + 1 < argc) {
                if (!read_decimal(argv[++i], machine.rtc_epoch)) return false;
            }
            else {
                // Keep the option index intact if the adapter did not consume it.
                int next = i;
                if (extra(a, next)) i = next;
                else if (!options.read(i, argc, argv, machine.max_frames)) return false;
            }
        }
        std::sort(machine.frame_capture_frames.begin(), machine.frame_capture_frames.end());
        machine.frame_capture_frames.erase(
            std::unique(machine.frame_capture_frames.begin(), machine.frame_capture_frames.end()),
            machine.frame_capture_frames.end());

        return true;
    }

    bool capturing(bool extra_capture) const {
        return extra_capture || !machine.frames_dir.empty() ||
               !ps2::os::env("PS2_NATIVE_SNAPSHOT").empty();
    }
};

}  // namespace host_runner
