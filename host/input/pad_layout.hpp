#pragma once

#include "input/key_layout.hpp"
#include <SDL_gamecontroller.h>

namespace host_input {
enum class Confirm { Cross, Circle };
enum class Shoulders { L1R1, L2R2 };

// SDL A confirms. When the shoulders take L2/R2, stick clicks take L1/R1.
constexpr std::uint16_t pad_mask(SDL_GameControllerButton button, Confirm confirm,
                                 Shoulders shoulders = Shoulders::L1R1) {
    using namespace keymap;
    const bool outer = shoulders == Shoulders::L2R2;
    switch (button) {
    case SDL_CONTROLLER_BUTTON_A: return confirm == Confirm::Cross ? pad_bit(Cross) : pad_bit(Circle);
    case SDL_CONTROLLER_BUTTON_B: return confirm == Confirm::Cross ? pad_bit(Circle) : pad_bit(Cross);
    case SDL_CONTROLLER_BUTTON_X: return pad_bit(Square);
    case SDL_CONTROLLER_BUTTON_Y: return pad_bit(Triangle);
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return outer ? pad_bit(L2) : pad_bit(L1);
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return outer ? pad_bit(R2) : pad_bit(R1);
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return outer ? pad_bit(L1) : pad_bit(L3);
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return outer ? pad_bit(R1) : pad_bit(R3);
    case SDL_CONTROLLER_BUTTON_BACK: return pad_bit(Select);
    case SDL_CONTROLLER_BUTTON_START: return pad_bit(Start);
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return pad_bit(DpadUp);
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return pad_bit(DpadDown);
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return pad_bit(DpadLeft);
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return pad_bit(DpadRight);
    default: return 0;
    }
}
}
