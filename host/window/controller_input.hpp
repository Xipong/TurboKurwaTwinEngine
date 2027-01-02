#pragma once

#include "input/pad_events.hpp"
#include "window/controller_ports.hpp"
#include <cstddef>
#include <type_traits>

namespace host_input {

// An event can outlive a disconnected controller. Resolve its SDL instance
// before touching any port. Poll-only clients retain short digital edges
// but do not synthesize digital taps from analog trigger motion.
inline void route_controller(const Ports &pads, PadEvents inputs, const SDL_Event &event,
                             bool allowed, auto mask, TriggerPair pair, auto emit) {
    const bool button = event.type == SDL_CONTROLLERBUTTONDOWN || event.type == SDL_CONTROLLERBUTTONUP;
    if (!button && !(inputs.triggers && event.type == SDL_CONTROLLERAXISMOTION &&
        (event.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || event.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT))) return;
    const int port = find_port(pads, button ? event.cbutton.which : event.caxis.which);
    if (port < 0) return;
    if (button) {
        inputs.button(port, mask(SDL_GameControllerButton(event.cbutton.button)),
                      event.type == SDL_CONTROLLERBUTTONDOWN, allowed);
    } else {
        const auto target = event.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? pair.left : pair.right;
        inputs.trigger(port, target.mask, event.caxis.value);
    }
    if constexpr (!std::is_same_v<decltype(emit), std::nullptr_t>) inputs.dispatch(port, allowed, emit);
}

// A keyboard sample can have its own timing boundary. Read the supplied
// controller clock only after that sample, not on entry to the poll.
inline PadPoll poll_controller(SDL_GameController *pad, PadPort port, bool allowed, auto keyboard,
                               auto clock, auto mask, auto axis, auto pressure, TriggerPair pair,
                               ps2::ControllerPresses *batch = nullptr) {
    return port.poll(pad != nullptr, allowed, keyboard,
        [&](auto &connection, auto &buttons, bool enabled, ps2::PadSample &sample) {
            return sample_controller(pad, connection, buttons, enabled, clock(), mask, axis, pressure, sample,
                {pair.left.mask, sample.*pair.left.value}, {pair.right.mask, sample.*pair.right.value}, batch);
        });
}

} // namespace host_input
