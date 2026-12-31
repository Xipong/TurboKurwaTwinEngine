#pragma once
#include "display_transaction.hpp"
#include "presentation.hpp"
#include <SDL.h>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace host_window {

// Monitor moves and hot-plugging can change both lists while a menu is open.
struct DisplayModes {
    SDL_DisplayMode desktop{};
    std::vector<std::pair<int, int>> sizes;
    std::vector<int> rates = host_presentation::presentation_rates;
};

inline DisplayModes display_modes(SDL_Window *window) {
    DisplayModes modes;
    const int display = window ? SDL_GetWindowDisplayIndex(window) : -1;
    if (display < 0) return modes;
    SDL_GetDesktopDisplayMode(display, &modes.desktop);
    const int count = SDL_GetNumDisplayModes(display);
    for (int i = 0; i < count; ++i) {
        SDL_DisplayMode mode{};
        if (SDL_GetDisplayMode(display, i, &mode) == 0) {
            modes.sizes.emplace_back(mode.w, mode.h);
            if (mode.refresh_rate > 0 && mode.refresh_rate <= 1000)
                modes.rates.push_back(mode.refresh_rate);
        }
    }
    return modes;
}

// The requested client size may differ from both the render target and the
// desktop. Set it outside fullscreen so SDL remembers the right restore size.
inline WindowMode observed_mode(SDL_Window *window, WindowMode windowed) {
    windowed.fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!windowed.fullscreen) SDL_GetWindowSize(window, &windowed.width, &windowed.height);
    return windowed;
}
inline bool set_window_mode(SDL_Window *window, WindowChange change, std::string &error) {
    const auto [target, update_restore, center_display] = change;
    const auto current = observed_mode(window, target);
    const bool resize = current.fullscreen ? update_restore :
        current.width != target.width || current.height != target.height;
    if (current.fullscreen && (resize || !target.fullscreen) && SDL_SetWindowFullscreen(window, 0) != 0) {
        error = SDL_GetError();
        return false;
    }
    if (resize || (current.fullscreen && !target.fullscreen)) {
        if (center_display >= 0) SDL_RestoreWindow(window);
        SDL_SetWindowSize(window, target.width, target.height);
        if (center_display >= 0) {
            const int center = SDL_WINDOWPOS_CENTERED_DISPLAY(center_display);
            SDL_SetWindowPosition(window, center, center);
        }
        int width{}, height{};
        SDL_GetWindowSize(window, &width, &height);
        if (width != target.width || height != target.height) {
            error = "OS rejected requested window size";
            return false;
        }
    }
    if (target.fullscreen && !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) &&
        SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) {
        error = SDL_GetError();
        return false;
    }
    if (bool(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != target.fullscreen) {
        error = "OS rejected fullscreen mode";
        return false;
    }
    return true;
}

template<class Commit>
DisplayResult change_window_mode(SDL_Window *window, WindowMode before, WindowChange change,
                                 Commit commit, std::string &error) {
    return display_transaction(before, change, [window](WindowChange request, std::string &why) {
        return set_window_mode(window, request, why);
    }, commit, error);
}

} // namespace host_window
