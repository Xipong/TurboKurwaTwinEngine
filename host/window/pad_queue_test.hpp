#pragma once

#include "window/pad_test.inl"

namespace {

// Deliberately do not pump here: hosts may need multiple edges in one
// event pass, several polls per latch, or a windowless keyboard (ID 0).
void queue_key(SDL_Scancode code, bool down, SDL_Window *window = nullptr) {
    SDL_Event event{};
    event.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.windowID = window ? SDL_GetWindowID(window) : 0;
    event.key.keysym.scancode = code;
    event.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    check(SDL_PushEvent(&event) == 1, "queue %s %d", SDL_GetScancodeName(code), int(down));
}

// Both edges precede the physical poll, which already reports release.
// Read through the guest serial port instead of checking host pulse flags.
void check_queued_tap(SDL_GameControllerButton button, std::uint16_t expected) {
    SDL_Event event{};
    event.cbutton.which = SDL_JoystickInstanceID(g_virtual[0].joystick);
    event.cbutton.button = button;
    for (auto type : {SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLERBUTTONUP}) {
        event.type = type;
        event.cbutton.state = type == SDL_CONTROLLERBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        check(SDL_PushEvent(&event) == 1, "controller edge queued");
    }
    pump();
    check(buttons(poll_state(0)) == expected, "tap reaches the next frame");
    pump();
    check(buttons(poll_state(0)) == 0, "tap released after exactly one latch");
    for (auto type : {SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLERBUTTONUP,
                      SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLERBUTTONUP}) {
        event.type = type;
        event.cbutton.state = type == SDL_CONTROLLERBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        check(SDL_PushEvent(&event) == 1, "repeat controller edge queued");
    }
    host_window::poll();
    host_window::poll();
    for (int tick = 0; tick < 4; ++tick) {
        ps2::latch_pads_now();
        check(buttons(poll_state(0)) == (tick % 2 ? 0 : expected), "two taps with a release gap, tick %d", tick);
    }
}

} // namespace
