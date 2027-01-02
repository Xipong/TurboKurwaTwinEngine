#pragma once

#include "input/analog.hpp"
#include "input/key_layout.hpp"
#include "pad_port.hpp"

namespace host_input {

// A borrowed view of the same two ports for hotplug, queue dispatch and
// physical polling. Only a host with an ordered action stream needs to
// retain trigger edges; pressure itself always comes from the next poll.
struct PadEvents {
    PortGate (&gameplay)[2];
    PortGate (&connection)[2];
    ControllerButtons (&buttons)[2];
    std::uint16_t *triggers = nullptr;

    PadPort port(int index) const { return {index, gameplay, connection, buttons}; }

    void device_changed(int index) const {
        port(index).device_changed();
        if (triggers) triggers[index] = 0;
    }

    void button(int index, std::uint16_t mask, bool down, bool allowed) const {
        port(index).button(mask, down, allowed);
    }

    void trigger(int index, std::uint16_t mask, int raw) const {
        if (!triggers) return;
        if (raw > trigger_threshold) triggers[index] |= mask;
        else triggers[index] &= ~mask;
    }

    // Dispatch the state *at the edge*, not SDL's final snapshot. A blocked
    // edge still updates held identity; no action may escape either gate.
    void dispatch(int index, bool allowed, auto emit) const {
        if (port(index).accepts_events(allowed))
            emit(index, std::uint16_t(buttons[index].held() | (triggers ? triggers[index] : 0)));
    }

    // After draining the queue, reconcile missed releases against hardware,
    // never against a merged sample containing keyboard bits or tap pulses.
    bool reconcile(int index, const PadPoll &result, std::uint16_t trigger_mask) const {
        if (!result.controller_ready) {
            if (triggers) triggers[index] = 0;
            return false;
        }
        if (!result.delivered && !result.rearmed) return false;
        if (triggers) triggers[index] = result.physical & trigger_mask;
        return true;
    }
};

// Keep the digital bit and its pressure byte together when changing layout.
struct PressureTarget {
    std::uint16_t mask;
    std::uint8_t ps2::PadSample::*value;
};
struct TriggerPair {
    PressureTarget left, right;
    constexpr std::uint16_t mask() const { return left.mask | right.mask; }
};
inline constexpr TriggerPair shoulder_triggers{{keymap::pad_bit(keymap::L2), &ps2::PadSample::l2},
                                               {keymap::pad_bit(keymap::R2), &ps2::PadSample::r2}};
inline constexpr TriggerPair face_triggers{{keymap::pad_bit(keymap::Square), &ps2::PadSample::square},
                                           {keymap::pad_bit(keymap::Cross), &ps2::PadSample::cross}};

} // namespace host_input
