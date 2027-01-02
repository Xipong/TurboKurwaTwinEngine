#pragma once

#include "controller_button_state.hpp"
#include "input/analog.hpp"
#include "ps2/sio2_ports.hpp"
#include <optional>
#include "window/game_controller.hpp"
#include <algorithm>
#include <string>

namespace host_input {
using Ports = SDL_GameController *[2];

inline int find_port(const Ports &pads, SDL_JoystickID id) {
    for (int port = 0; port < 2; ++port)
        if (pads[port] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[port])) == id)
            return port;
    return -1;
}

inline void open_controller(Ports &pads, int device, auto reset) {
    using namespace host_window;
    if (find_port(pads, SDL_JoystickGetDeviceInstanceID(device)) >= 0) return;
    for (int port = 0; port < 2; ++port) {
        if (pads[port]) continue;
        auto *pad = pads[port] = SDL_GameControllerOpen(device);
        reset(port);
        if (pad) std::fprintf(stderr, "[pad] %s (%s) in port %d\n", or_unknown(SDL_GameControllerName(pad)), pad_kind(pad), port + 1);
        else std::fprintf(stderr, "[pad] cannot open controller %d: %s\n", device, SDL_GetError());
        return;
    }
    std::fprintf(stderr, "[pad] %s is waiting: both ports have a controller\n", or_unknown(SDL_GameControllerNameForIndex(device)));
}

inline bool close_controller(Ports &pads, SDL_JoystickID id, bool log, auto reset) {
    const int port = find_port(pads, id);
    if (port < 0) return false;
    auto *pad = pads[port];
    std::fprintf(stderr, "[pad] %s unplugged from port %d\n", host_window::or_unknown(SDL_GameControllerName(pad)), port + 1);
    host_window::update_rumble(pad, port, false, log);
    SDL_GameControllerClose(pad);
    pads[port] = nullptr;
    reset(port);
    return true;
}

// Recheck waiting devices when a port frees up. Keep each connected owner.
inline void open_available(const Ports &pads, auto open) {
    for (int device = 0; device < SDL_NumJoysticks() && (!pads[0] || !pads[1]); ++device)
        if (SDL_IsGameController(device)) open(device);
}

inline void device_event(const SDL_Event &event, auto open, auto close, auto scan) {
    if (event.type == SDL_CONTROLLERDEVICEADDED) open(event.cdevice.which);
    if (event.type == SDL_CONTROLLERDEVICEREMOVED && close(event.cdevice.which)) scan();
    if (event.type == SDL_JOYDEVICEADDED && !SDL_IsGameController(event.jdevice.which))
        std::fprintf(stderr, "[pad] %s is not used: SDL knows no button layout for it (docs/sound-pad.md: gamecontrollerdb.txt)\n",
                     host_window::or_unknown(SDL_JoystickNameForIndex(event.jdevice.which)));
}

struct Trigger {
    std::uint16_t bit;
    std::uint8_t &pressure;
};

struct ControllerSample {
    bool ready{};
    std::uint16_t buttons{};
};

// A newly connected device must be neutral independently of any keyboard
// already driving this port. Keep the physical mask separate from tap pulses.
inline ControllerSample sample_controller(SDL_GameController *pad, PortGate &connection, ControllerButtons &buttons,
                                          bool allowed, std::uint64_t frame, auto mask, auto axis, auto pressure,
                                          auto &sample, Trigger left, Trigger right,
                                          ps2::ControllerPresses *batch = nullptr) {
    if (batch) *batch = {};
    if (!pad) return {};
    auto &[rx, ry, lx, ly] = sample.axes;
    auto &pressed = sample.buttons;
    std::uint16_t physical = 0;
    bool held = false;
    for (int b = SDL_CONTROLLER_BUTTON_A; b <= SDL_CONTROLLER_BUTTON_DPAD_RIGHT; ++b) {
        const auto button = SDL_GameControllerButton(b);
        if (!SDL_GameControllerGetButton(pad, button)) continue;
        held = true;
        physical |= mask(button);
    }
    const int lt = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    const int rt = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
    if (connection.blocked()) {
        const bool released = !held && lt <= trigger_threshold && rt <= trigger_threshold &&
            neutral(0, axis(pad, SDL_CONTROLLER_AXIS_LEFTX), axis(pad, SDL_CONTROLLER_AXIS_LEFTY),
                       axis(pad, SDL_CONTROLLER_AXIS_RIGHTX), axis(pad, SDL_CONTROLLER_AXIS_RIGHTY));
        buttons.reset();
        connection.deliver(true, released);
        return {};
    }
    const auto desktop = pressed;
    const auto active = buttons.sample(physical, frame, allowed, batch);
    // Closed gates must still see raw holds for their neutral check. Once
    // open, never merge a suppressed hold back into the delivered level.
    pressed |= allowed ? active : physical;
    if (batch) batch->other = desktop;
    const auto apply = [&](int value, Trigger target) {
        if (value <= trigger_threshold) return;
        physical |= target.bit;
        if (batch) batch->other |= target.bit;
        // A live desktop key wins immediately. A queued digital face button
        // wins at latch, so keep the pedal pressure for its release gap.
        if ((batch ? desktop : pressed) & target.bit) return;
        pressed |= target.bit;
        target.pressure = pressure(value, target.bit);
    };
    apply(lt, left);
    apply(rt, right);
    if (lx == 0x80) lx = axis(pad, SDL_CONTROLLER_AXIS_LEFTX);
    if (ly == 0x80) ly = axis(pad, SDL_CONTROLLER_AXIS_LEFTY);
    if (rx == 0x80) rx = axis(pad, SDL_CONTROLLER_AXIS_RIGHTX);
    if (ry == 0x80) ry = axis(pad, SDL_CONTROLLER_AXIS_RIGHTY);
    return {true, physical};
}

inline void log_pad(int port, const ps2::PadSample &sample) {
    static std::optional<ps2::PadSample> last[2];
    if (last[port] == sample) return;
    last[port] = sample;
    const auto &[rx, ry, lx, ly] = sample.axes;
    const auto pressed = sample.buttons;
    static const char *const labels[] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                         "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};
    std::string names;
    for (int i = 0; i < 16; ++i)
        if (pressed & (1u << i)) names += std::string(" ") + labels[i];
    std::fprintf(stderr, "[pad] frame %llu port %d buttons %04X%s, left stick %u %u, right stick %u %u, l2 %u r2 %u cross %u square %u\n",
                 static_cast<unsigned long long>(ps2::frames_run()), port + 1, pressed, names.empty() ? " none" : names.c_str(),
                 lx, ly, rx, ry, sample.pressure(10), sample.pressure(11), sample.pressure(6), sample.pressure(7));
}
} // namespace host_input
