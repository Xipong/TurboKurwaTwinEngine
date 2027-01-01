#include "controller_button_state.hpp"
#include "input/key_layout.hpp"
#include "input/client_viewport.hpp"
#include <climits>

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

    // Both the gameplay gate and UI transport use the same half-open scene.
    view.update(scaled, false, true, fit);
    int x = 7, y = 9;
    if (desktop_input::normalize_pointer(view.scene, 109, 0, x, y) || x != 7 || y != 9) return 26;
    if (!desktop_input::normalize_pointer(view.scene, 536, 0, x, y) || x != 32768 || y != 0) return 27;
    view.scene = {INT_MAX - 2, INT_MIN, 4, INT_MAX};
    if (!view.contains(INT_MAX, -2) || view.contains(INT_MIN, -2) ||
        !desktop_input::normalize_pointer(view.scene, INT_MAX, -2, x, y) || x != 32768 || y != 65535) return 28;

    // Move the old set to each displaced action, but never to the read-only
    // suffix. Alternate inputs stay ordered and must not be duplicated.
    keymap::Bindings<4> bindings;
    bindings.inputs[0] = {4, 5, 6};
    bindings.inputs[1] = {7, 5, 6};
    bindings.inputs[2] = {6};
    bindings.inputs[3] = {6, 8};
    const auto changed = bindings.swap_input(0, 6, 3);
    if (changed != std::vector{0, 1, 2, 3} || bindings.inputs[0] != std::vector{6} ||
        bindings.inputs[1] != std::vector{7, 5, 4} || bindings.inputs[2] != std::vector{4, 5} ||
        bindings.inputs[3] != std::vector{8} || !bindings.swap_input(0, 6, 3).empty()) return 29;

    // Primary-key editing promotes an existing alternate in place. It does
    // not displace a leading mouse binding or silently steal another key.
    bindings.inputs[0] = {keymap::kMouseLeft, 9, 10};
    const auto before = bindings;
    if (bindings.replace_primary_key(0, 8, 512) || bindings != before) return 30;
    if (!bindings.replace_primary_key(0, 10, 512) ||
        bindings.inputs[0] != std::vector{keymap::kMouseLeft, 10, 9}) return 31;
    bindings.inputs[1] = {keymap::kWheelDown};
    if (!bindings.replace_primary_key(1, 11, 512) || bindings.inputs[1] != std::vector{11, keymap::kWheelDown} ||
        bindings.replace_primary_key(1, keymap::kMouseRight, 512) || bindings.replace_primary_key(-1, 12, 512)) return 32;
    return 0;
}
