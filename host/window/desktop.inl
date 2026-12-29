// Compiled by the desktop adapter. The game owns its display policy, cursor,
// settings, and any resources that need SDL's application directory.
#include "window/sdl_session.hpp"
#include "window/controls_internal.hpp"
#include "window/audio.hpp"
#include "ps2/os.hpp"
#include <SDL_syswm.h>
#include <cstdio>
#include <memory>
#include <string>

namespace host_window {

SDL_Window *g_window = nullptr;

// Windowed and scripted input use the same keyboard profile and log policy.
void initialize_bindings() {
    const auto pad_log = ps2::os::env("PS2_PAD_LOG");
    g_pad_log = !pad_log.empty() && pad_log != "0";
    g_keys_path = ps2::os::env("PS2_KEYS");
    if (g_keys_path.empty()) g_keys_path = ps2::os::utf8(ps2::os::path(ps2::g_options.user_data_dir) / "keys.ini");
    if (const std::string word = ps2::os::env("PS2_LOOK"); !word.empty()) {
        for (int i = 0; i < keymap::kLookCount; ++i)
            if (word == keymap::look_word(i) || word == std::to_string(i)) g_look = i, g_look_forced = true;
        if (!g_look_forced) std::fprintf(stderr, "[video] PS2_LOOK=%s is not crisp, crisp_edges, soft, soft_edges, sharp, sharp_edges or 0 to 5, ignored\n", word.c_str());
    }
    load_keys();
}

static bool initialize_desktop(bool (*prepare_resources)(const char *) = nullptr,
                               void (*prepare_input)() = nullptr) {
    const std::string script = ps2::os::env("PS2_PAD_SCRIPT");
    configure_audio_notices();
    if (!script.empty()) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef _WIN32
    SDL_SetHint("SDL_WINDOWS_DPI_AWARENESS", "permonitorv2");
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
    const std::unique_ptr<char, decltype(&SDL_free)> base_path(SDL_GetBasePath(), SDL_free);
    if (prepare_resources && !prepare_resources(base_path.get())) {
        SDL_Quit();
        return false;
    }
    if (base_path) {
        const std::string db = std::string(base_path.get()) + "gamecontrollerdb.txt";
        if (SDL_RWops *file = SDL_RWFromFile(db.c_str(), "rb")) std::fprintf(stderr, "[pad] %d button layouts from %s\n", SDL_GameControllerAddMappingsFromRW(file, 1), db.c_str());
    }
    if (!script.empty()) load_pad_script(script);
    if (prepare_input) prepare_input();
    initialize_bindings();
    return true;
}

struct WindowSize {
    int width{}, height{}, pixels_w{}, pixels_h{};
};

static bool create_window(int width, int height, bool fullscreen, WindowSize &size) {
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
#ifdef __APPLE__
    flags |= SDL_WINDOW_METAL;
#endif
    g_game_title = ps2::os::env("PS2_WINDOW_TITLE");
    const std::string initial_title = g_game_title.empty() ? g_speed_title : g_game_title + "   |   " + g_speed_title;
    g_window = SDL_CreateWindow(initial_title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height, flags);
    if (!g_window) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }
    SDL_GetWindowSize(g_window, &size.width, &size.height);
    SDL_GetWindowSizeInPixels(g_window, &size.pixels_w, &size.pixels_h);
    return true;
}

static void show_window(int audio_buffer, bool mute_background) {
    SDL_ShowWindow(g_window);
    SDL_RaiseWindow(g_window);
    g_desktop.bind(g_window);
#ifdef _WIN32
    SDL_SysWMinfo wm_info;
    SDL_VERSION(&wm_info.version);
    if (SDL_GetWindowWMInfo(g_window, &wm_info) && wm_info.subsystem == SDL_SYSWM_WINDOWS) {
        ShowWindow(static_cast<HWND>(wm_info.info.win.window), SW_SHOWNORMAL);
        SetForegroundWindow(static_cast<HWND>(wm_info.info.win.window));
    }
#endif
    initialize_audio(audio_buffer, mute_background && !g_desktop.focused());
    open_available_pads();
}

static void show_start_notice() {
    g_notice_text = kStartNotice;
    g_notice_until = SDL_GetTicks() + 30000;
    refresh_title();
}

} // namespace host_window
