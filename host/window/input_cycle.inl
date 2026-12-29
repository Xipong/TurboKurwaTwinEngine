// The SDL owner drains one queue before polling physical state. The adapter
// owns game actions, its settings model and the final controller projection.
#include "window/input_diagnostics.hpp"
#include "window/pad_script.hpp"
#include "window/audio_state.hpp"
#include "keyboard_policy.hpp"

namespace host_window {

// The first pad shares port 0 with the keyboard. Port 1 is controller-only.
desktop_input::State g_desktop;
SDL_GameController *g_pads[2]{};
bool g_pad_log = false;
static host_input::PadScript g_script;

void load_pad_script(const std::string &path) {
    g_script.load(path, host_input::PadScript::Mode::windowed);
}

void poll() {
    if (g_window) show_speed(g_pipe);
    window_stage("window thread: starting a pass of poll()");
    // Windowless scripts supply their own virtual keyboard and controllers.
    const bool focused = !g_window || SDL_GetKeyboardFocus() == g_window;
    const bool lost_focus = g_desktop.focused() && !focused;
    g_desktop.set_focus(focused);
    if (lost_focus) suspend_gameplay();
    const bool wide = prepare_controls();
    if (!g_script.empty()) g_script.play();
    ps2::quick_watchdog();
    take_key_card_answer();
    SDL_Event e;
    while (timed_poll_event(e)) {
#ifdef _WIN32
        namespace response = ps2::diagnostics::input_response;
        const auto input_tick = response::enabled() ? response::qpc() : 0;
        const auto input_frame = input_tick ? ps2::frames_run() : 0;
#endif
        window_stage("handling a window event");
        const EventTimer event_timer{e.type};
        if ((desktop_input::desktop_event(e) || e.type == SDL_WINDOWEVENT) && !g_desktop.owns(e)) continue;
        // Menu/capture handlers precede State::handle. A repeated DOWN must
        // not activate a new page before the corresponding physical release.
        if (e.type == SDL_MOUSEBUTTONDOWN && g_desktop.mouse_held(e.button.button)) continue;
        if (e.type == SDL_WINDOWEVENT) log_window_audio_event(e.window);
#ifdef _WIN32
        if (input_tick && response::includes(input_frame)) trace_input(e, input_tick, input_frame);
#endif
        if (e.type == SDL_QUIT) {
            close_window();
            continue;
        }
        if (!route_input(e, wide)) continue;
        if (e.type == SDL_KEYDOWN && g_window && keyboard_policy::host_keydown(e, SDL_GetWindowID(g_window), g_desktop.focused())) {
            const auto key = e.key.keysym.scancode;
            if (is_help_key(key))
                show_key_card((std::string("key ") + SDL_GetScancodeName(key) + " went down").c_str());
            handle_hotkey(key);
        }
        if (e.type == SDL_WINDOWEVENT) {
            const auto event = e.window.event;
            if (!g_note_text.empty() && (event == SDL_WINDOWEVENT_SIZE_CHANGED || event == SDL_WINDOWEVENT_RESTORED ||
                                         event == SDL_WINDOWEVENT_EXPOSED)) paint_notice();
            if (event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                g_focus_gained_ticks = SDL_GetTicks();
                reload_keys_if_changed();
            }
            if (event == SDL_WINDOWEVENT_FOCUS_GAINED || event == SDL_WINDOWEVENT_FOCUS_LOST)
                refresh_cursor();
        }
        if (e.type == SDL_AUDIODEVICEADDED || e.type == SDL_AUDIODEVICEREMOVED) audio_device_event(e.adevice);
        host_input::device_event(e, open_pad, close_pad, open_available_pads);
    }
    if (g_pipe) g_pipe->request_muted(mute_background_audio() && !g_desktop.focused());
    if (!ps2::halted()) recover_audio_device(); // never from the device callback
    const ControllerTimer timer;
    poll_controllers();
    if (g_window) show_notice();
}

} // namespace host_window
