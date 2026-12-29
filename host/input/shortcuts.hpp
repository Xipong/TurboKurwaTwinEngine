#pragma once
#include <SDL_scancode.h>

namespace keymap {

// The key file and the SDL owner agree on the program's physical shortcuts.
enum class Shortcut { none, look, save, load, report, fullscreen };
constexpr Shortcut shortcut(int input) {
    switch (input) {
    case SDL_SCANCODE_F2: return Shortcut::look;
    case SDL_SCANCODE_F5: return Shortcut::save;
    case SDL_SCANCODE_F8: return Shortcut::load;
    case SDL_SCANCODE_F9: return Shortcut::report;
    case SDL_SCANCODE_F11: return Shortcut::fullscreen;
    default: return Shortcut::none;
    }
}

}  // namespace keymap
