#pragma once

#include "ps2/system.hpp"
#include "input/key_layout.hpp"

#include <SDL.h>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace host_window {
inline void update_rumble(SDL_GameController *pad, int port, bool enabled, bool log) {
    static double last_strong[2] = {};
    static bool last_weak[2] = {};
    static Uint32 sent[2] = {};
    if (!pad) return;
    const std::uint16_t motors = enabled ? ps2::pad_rumble(port) : 0;
    const double strong = (motors >> 8) < 16 ? 0.0 : std::sqrt((motors >> 8) / 255.0);
    const bool weak = motors & 1u;
    const Uint32 now = SDL_GetTicks();
    if (std::fabs(strong - last_strong[port]) <= 0.08 && weak == last_weak[port] && (!(strong > 0.0 || weak) || now - sent[port] < 100)) return;
    if (log && (strong != last_strong[port] || weak != last_weak[port]))
        std::fprintf(stderr, "[pad] frame %llu port %d rumble: large motor %u, small motor %s\n", static_cast<unsigned long long>(ps2::frames_run()), port + 1,
                     motors >> 8, weak ? "on" : "off");
    last_strong[port] = strong;
    last_weak[port] = weak;
    sent[port] = now;
    SDL_GameControllerRumble(pad, static_cast<Uint16>(strong * 65535.0), weak ? 0xFFFF : 0, strong > 0.0 || weak ? 200 : 0);
}

inline const char *pad_kind(SDL_GameController *pad) {
    switch (SDL_GameControllerGetType(pad)) {
    case SDL_CONTROLLER_TYPE_XBOX360: return "Xbox 360";
    case SDL_CONTROLLER_TYPE_XBOXONE: return "Xbox One/Series";
    case SDL_CONTROLLER_TYPE_PS3: return "DualShock 3";
    case SDL_CONTROLLER_TYPE_PS4: return "DualShock 4";
    case SDL_CONTROLLER_TYPE_PS5: return "DualSense";
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: return "Switch Pro";
    case SDL_CONTROLLER_TYPE_VIRTUAL: return "virtual";
    default: return "generic";
    }
}

inline const char *or_unknown(const char *name) { return name ? name : "a controller"; }

// A diagonal key pair should push the stick just as far as a single key.
inline void push_stick(int dx, int dy, std::uint8_t &x, std::uint8_t &y) {
    const bool diagonal = dx != 0 && dy != 0;
    if (dx) x = diagonal ? static_cast<std::uint8_t>(0x80 + dx * 90) : (dx < 0 ? 0x00 : 0xFF);
    if (dy) y = diagonal ? static_cast<std::uint8_t>(0x80 + dy * 90) : (dy < 0 ? 0x00 : 0xFF);
}
// Opposite directions cancel. A menu may already have consumed the left
// stick as navigation. Keyboard steering needs the horizontal input only.
inline bool keyboard_sticks(const auto &down, bool use_left, std::uint8_t &lx, std::uint8_t &ly,
                            std::uint8_t &rx, std::uint8_t &ry) {
    const auto axis = [&](int negative, int positive) {
        return int(down.test(positive)) - int(down.test(negative));
    };
    const int dx = use_left ? axis(keymap::LeftLeft, keymap::LeftRight) : 0;
    if (use_left) push_stick(dx, axis(keymap::LeftUp, keymap::LeftDown), lx, ly);
    push_stick(axis(keymap::RightLeft, keymap::RightRight), axis(keymap::RightUp, keymap::RightDown), rx, ry);
    return dx != 0;
}
} // namespace host_window
