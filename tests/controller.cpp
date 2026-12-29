#include "controller_button_state.hpp"
#include "input/key_layout.hpp"
#include "input/client_viewport.hpp"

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
    // A physical key may have several assignments, including a host action.
    // The guest sees only the corresponding digital buttons.
    keymap::Bindings<keymap::Help + 1> keys;
    keys.inputs[keymap::Cross] = {-1, 0, 3, 99};
    keys.inputs[keymap::L3] = {3};
    keys.inputs[keymap::Help] = {3};
    keys.inputs[keymap::LeftLeft] = {5};
    std::bitset<8> state;
    state.set(3).set(5);
    const auto down = keys.resolve(state);
    if (down.count() != 4 || !down.test(keymap::Help) || !down.test(keymap::LeftLeft)) return 16;
    if (keymap::pad_buttons(down) != ((1u << 14) | (1u << 1))) return 17;
    state.reset(3);
    if (keymap::pad_buttons(keys.resolve(state))) return 18;
    state.reset();
    if (keys.resolve(state).any()) return 19;
    // At 125% DPI a second fit of the logical client admits the black
    // column at x=109 and loses the last drawable column at x=961.
    desktop_input::InputViewport view;
    const auto fit = [](int w, int h, bool wide) { return ps2::native_video::fit(w, h, wide); };
    constexpr desktop_input::WindowGeometry scaled{1071, 639, 1339, 799};
    if (!view.update(scaled, false, true, fit)) return 20;
    if (view.contains(109, 0) || !view.contains(110, 0) || !view.contains(961, 638) || view.contains(962, 638)) return 21;
    if (view.update(scaled, false, true, fit) || view.revision != 1) return 22;
    if (!view.update(scaled, false, false, fit) || view.revision != 2) return 23;
    if (!view.update({1071, 639, 1071, 639}, false, true, fit) || !view.contains(109, 0) || view.contains(961, 0)) return 24;
    if (!view.update({}, false, true, fit) || view.contains(0, 0)) return 25;
    return 0;
}
