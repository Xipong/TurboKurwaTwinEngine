#include "controller_button_state.hpp"

int main() {
    host_input::ControllerButtons pad;
    constexpr std::uint16_t tap=0x8000, hold=0x0001;
    // Both edges of the tap arrive before polling. Repeated presentation
    // samples of one game frame must see the same pulse.
    pad.event(tap|hold,true,true);
    pad.event(tap,false,true);
    if(pad.held()!=hold)return 1;
    if(pad.sample(hold,41,true)!=(tap|hold) || pad.sample(hold,41,true)!=(tap|hold))return 2;
    if(pad.sample(hold,42,true)!=hold)return 3;

    // Focus loss cancels a queued tap and blocks a held button until release.
    pad.event(tap,true,true);
    pad.event(tap,false,true);
    pad.suppress();
    if(pad.held()!=hold || pad.sample(hold,43,true))return 4;
    if(pad.sample(0,44,true) || pad.sample(hold,45,true)!=hold)return 5;
    if(pad.sample(hold,46,false) || pad.sample(hold,47,true))return 6;

    pad.reset();
    if(pad.held() || pad.sample(0,48,true))return 7;
    if(pad.sample(hold,49,true)!=hold)return 8;
    // A held control on a new or refocused port must release first.
    host_input::PortGate gate;
    gate.suspend();
    const auto center = [](std::uint16_t mask, std::uint8_t x) {
        return host_input::neutral(mask, x, 128, 128, 128);
    };
    if (gate.deliver(true, center(tap, 128)) || !gate.blocked()) return 9;
    if (gate.deliver(true, center(0, 96)) || !gate.blocked()) return 10;
    if (gate.deliver(true, center(0, 160)) || !gate.blocked()) return 11;
    if (gate.deliver(true, center(0, 97)) || gate.blocked()) return 12;
    if (!gate.deliver(true, center(hold, 159))) return 13;
    if (gate.deliver(false, center(0, 128)) || !gate.blocked()) return 14;
    if (gate.deliver(true, center(0, 159)) || gate.blocked()) return 15;
    return 0;
}
