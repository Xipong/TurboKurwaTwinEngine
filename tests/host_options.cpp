#include "host_options.hpp"
#include <initializer_list>

namespace fs = std::filesystem;
using ps2::os::env;

static bool run(std::initializer_list<const char *> args, bool window = true, bool capture = false) {
    host_options::Options options;
    std::uint64_t frames{};
    for (int i = 0; i < int(args.size()); ++i)
        if (!options.read(i, int(args.size()), args.begin(), frames)) return false;
    return options.apply_timing(fs::current_path(), window, frames, capture);
}

int main() {
    // Embedded launchers and QA routes supply values without CLI overrides.
    if (!ps2::os::set_env("PS2_FRAME_LOG", "qa.log") || !ps2::os::set_env("PS2_HITCH_LOG", "15") ||
        !run({"--frames", "300"}, false, true) || env("PS2_FRAME_LOG") != "qa.log" ||
        env("PS2_HITCH_LOG") != "15") return 1;
    if (!run({"--audio-clock", "--audio-owner-trace", "--audio-device", "SDL Output",
              "--background-audio", "mute", "--audio-mode", "direct", "--master-volume", "100"}) ||
        env("PS2_AUDIO_CLOCK") != "1" || env("PS2_AUDIO_OWNER_TRACE") != "1" ||
        env("PS2_AUDIO_DEVICE") != "SDL Output" || env("PS2_AUDIO_BACKGROUND") != "mute" ||
        env("PS2_AUDIO_STRETCH") != "0" || env("PS2_NO_BEEP") != "1" ||
        env("PS2_MASTER_VOLUME") != "100") return 2;
    if (!run({"--audio-device", "", "--audio-mode", "adaptive", "--background-audio", "play"}) ||
        !env("PS2_AUDIO_DEVICE").empty() || env("PS2_AUDIO_STRETCH") != "1" ||
        env("PS2_NO_BEEP") != "0" || env("PS2_AUDIO_BACKGROUND") != "play") return 3;
    for (auto value : {"256", "512", "1024", "2048"})
        if (!run({"--audio-buffer", value}) || env("PS2_AUDIO_BUFFER") != value) return 4;
    if (run({"--audio-device", " pad"}) || run({"--background-audio", "yes"}) ||
        run({"--audio-buffer", "1000"}) || run({"--audio-mode"}) || run({"--audio-mode", "off"}) ||
        run({"--audio-clock", "--audio-clock"}) || run({"--master-volume", "101"}) ||
        run({"--master-volume", "1x"})) return 5;

    // Validation does not create the file. The frame logger owns exclusive creation.
    const char *name = "host-options-frames.TXT";
    if (!run({"--hitch-ms", "40", "--frame-timing", name, "--frames", "2"}) ||
        env("PS2_HITCH_LOG") != "40" || ps2::os::path(env("PS2_FRAME_LOG")) != fs::current_path() / name ||
        !run({"--frames", "36000", "--frame-timing", name, "--hitch-ms", "1000"})) return 6;
    if (run({"--hitch-ms", "40", "--frames", "2"}) || run({"--frame-timing", name}) ||
        run({"--frame-timing", name, "--frames", "2"}, false) ||
        run({"--frame-timing", name, "--frames", "2"}, true, true) ||
        run({"--frame-timing", "../outside.txt", "--frames", "2"}) ||
        run({"--frame-timing", "wrong.dat", "--frames", "2"})) return 7;
    for (auto value : {"0", "1", "36001", "2x", "-1"})
        if (run({"--frame-timing", name, "--frames", value, "--hitch-ms", "40"})) return 8;
    for (auto ms : {"39", "1001", "40x"})
        if (run({"--frame-timing", name, "--frames", "60", "--hitch-ms", ms})) return 9;
    return 0;
}
