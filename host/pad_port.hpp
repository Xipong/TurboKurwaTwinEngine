#pragma once

#include "controller_button_state.hpp"
#include "ps2/sio2_ports.hpp"

namespace host_input {

struct PadPoll {
    ps2::PadSample sample;
    bool delivered{};
    bool rearmed{};
    bool controller_ready{};
    std::uint16_t physical{}; // excludes keyboard input and short-press pulses
};

// Window-thread view of the state shared by hotplug, queued edges and polling.
// A replacement device must release independently of the keyboard on port 0.
// Focus/capture loss instead gates the merged sample, including both sticks.
class PadPort {
public:
    PadPort(int index, PortGate (&ports)[2], PortGate (&devices)[2], ControllerButtons (&edges)[2])
        : port(index), gameplay(ports[index]), connection(devices[index]), buttons(edges[index]) {}

    // Focus can leave and return between polls. Retire queued presses now,
    // without treating the still-attached devices as new connections.
    static void suspend_all(PortGate (&ports)[2], ControllerButtons (&edges)[2]) {
        for (auto &gate : ports) gate.suspend();
        for (auto &buttons : edges) buttons.suppress();
    }

    void device_changed() const {
        connection.suspend();
        buttons.reset();
    }

    bool accepts_events(bool game_allowed) const {
        return game_allowed && !connection.blocked() && !gameplay.blocked();
    }

    void button(std::uint16_t mask, bool down, bool game_allowed) const {
        // Even a blocked edge must update held identity and handle releases.
        buttons.event(mask, down, accepts_events(game_allowed));
    }

    // Merge the desktop first so its digital pressure and non-centred axes
    // win. Always sample hardware, even while blocked: only a physical poll
    // may release a gate. Neither polling nor presentation advances a frame.
    PadPoll poll(bool has_controller, bool game_allowed,
                 auto read_keyboard, auto read_controller) const {
        PadPoll result;
        auto &sample = result.sample;
        auto &[rx, ry, lx, ly] = sample.axes;
        if (port == 0) read_keyboard(sample.buttons, lx, ly, rx, ry);
        const auto device = read_controller(connection, buttons, game_allowed && !gameplay.blocked(), sample);
        result.controller_ready = device.ready;
        result.physical = device.buttons;
        result.delivered = gameplay.deliver(game_allowed, neutral(sample.buttons, lx, ly, rx, ry));
        if (!result.delivered) {
            // The release poll re-arms events but is not itself a game sample.
            result.rearmed = !gameplay.blocked();
            sample = {};
        }
        sample.connected = port == 0 || has_controller;
        return result;
    }

private:
    int port;
    PortGate &gameplay;
    PortGate &connection;
    ControllerButtons &buttons;
};

} // namespace host_input
