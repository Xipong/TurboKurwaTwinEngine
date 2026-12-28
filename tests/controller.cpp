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
    return 0;
}
