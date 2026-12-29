#pragma once
#include "audio_output_device.hpp"
#include "stretch.hpp"
#include <string_view>
namespace host_window {
// Freeze the SDL request at startup, including across output recovery.
constexpr int audio_buffer_frames(std::string_view value, int fallback) {
    if (value == "256") return 256;
    if (value == "512") return 512;
    if (value == "1024") return 1024;
    if (value == "2048") return 2048;
    return fallback;
}
// The SDL owner changes device identity; EE produces PCM and the callback consumes it.
const ps2sound::OutputChoiceCache &audio_choices(bool force);
extern ps2sound::OutputDeviceRecovery g_audio;
extern ps2sound::SoundPipe *g_pipe;
}