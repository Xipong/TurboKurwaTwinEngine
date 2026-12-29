#pragma once
#include "window/platform.hpp"
#include "window/pacing.hpp"
namespace host_window {
int configured_audio_buffer();
void initialize_audio(int buffer_frames, bool muted);
void configure_audio_notices();
void request_audio_notice(int kind);
void recover_audio_device();
void audio_device_event(const SDL_AudioDeviceEvent &event);
void log_window_audio_event(const SDL_WindowEvent &event);
void finish_audio();
}