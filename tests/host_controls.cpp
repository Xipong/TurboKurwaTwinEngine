#include "input/binding_edits.hpp"
#include "input/mouse_profile.hpp"
#include "input/pad_events.hpp"
#include "window/notification_text.hpp"

#include <cstdio>

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #condition); return 1; } } while (false)

static int profiles() {
    keymap::Bindings<4> keys;
    keys.inputs[0] = {1, 7};
    keys.inputs[1] = {90, 91};
    keys.inputs[3] = {7};
    keymap::suppress_conflicts(keys, 3);
    CHECK(keys.inputs[3].empty());
    auto next = keys;
    next.inputs[0] = {1};
    keymap::BindingEdits edits;
    edits.compare(keys, next, 3, 7);
    CHECK(edits.rows() == std::vector<int>({0, 3}));
    CHECK(!edits.commit({3, 1}, [](const auto &) { return false; }));
    CHECK(edits.commit({}, [](const auto &rows) { return rows == std::vector<int>({0, 3, 1}); }));
    CHECK(edits.rows().empty());
    const auto restore = [&] {
        return keymap::recover_binding(keys, 1, [](int k) { return k >= 90; }, [](int k) { return k == 2; },
                                       {1, 2}, 1, 8, [](int k) { return k != 3; });
    };
    CHECK(restore() == 4 && keys.inputs[1] == std::vector<int>({4, 90, 91}));
    CHECK(!restore());

    host_input::MouseProfile mouse;
    int errors = 0;
    const auto parse = [&](const char *name, const char *value) {
        return mouse.parse(name, value, [](const auto &v) { return v; }, [&](const char *) { ++errors; });
    };
    CHECK(!parse("unrelated", "0") && !mouse.enabled());
    CHECK(parse("mousestick", "right") && parse("mouseinvert", "xy"));
    CHECK(parse("mousespeed", "2.5") && parse("mousedeadzone", "10"));
    CHECK(mouse.speed == 2.5 && mouse.deadzone == 0.1 && mouse.invert == 3);
    const auto saved = mouse;
    CHECK(parse("mousestick", "both") && parse("mouseinvert", "z"));
    CHECK(parse("mousespeed", "nan") && parse("mousedeadzone", "20%"));
    CHECK(errors == 4 && mouse == saved);
    host_input::MouseStick motion;
    motion.move(64, -64);
    std::uint8_t lx = 128, ly = 128, rx = 255, ry = 128;
    mouse.merge(motion, 16, lx, ly, rx, ry);
    CHECK(lx == 128 && ly == 128 && rx == 255 && ry == 255);
    rx = 128;
    mouse.merge(motion, 16, lx, ly, rx, ry);
    CHECK(rx == 0 && ry == 255);
    return 0;
}

static int controller() {
    using namespace host_input;
    PortGate gameplay[2], devices[2];
    ControllerButtons edges[2];
    std::uint16_t triggers[2]{};
    PadEvents inputs{gameplay, devices, edges, triggers};
    int count = 0, last = -1;
    const auto emit = [&](int port, std::uint16_t held) { ++count; if (!port) last = held; };
    inputs.trigger(0, 0x100, trigger_threshold + 1);
    inputs.trigger(0, 0x200, trigger_threshold);
    inputs.button(0, 8, true, true);
    inputs.dispatch(0, true, emit);
    CHECK(count == 1 && last == 0x108);
    inputs.button(0, 8, false, true);
    inputs.dispatch(0, true, emit);
    CHECK(count == 2 && last == 0x100);
    CHECK(edges[0].sample(0, 19, true) == 8 && edges[0].sample(0, 19, true) == 8);
    CHECK(edges[0].sample(0, 20, true) == 0);
    PadPoll poll;
    poll.controller_ready = poll.delivered = true;
    poll.sample.buttons = 0x308;
    poll.physical = 0x200;
    CHECK(inputs.reconcile(0, poll, shoulder_triggers.mask()) && triggers[0] == 0x200);
    inputs.device_changed(1);
    inputs.button(1, 1, true, true);
    inputs.dispatch(1, true, emit);
    CHECK(count == 2 && edges[1].held() == 1 && !devices[0].blocked());
    inputs.device_changed(0);
    inputs.dispatch(0, true, emit);
    CHECK(count == 2 && !triggers[0] && !edges[0].held());
    poll.sample.*face_triggers.left.value = 72;
    poll.sample.buttons = face_triggers.left.mask;
    CHECK(poll.sample.pressure(7) == 72 && !poll.sample.pressure(6));
    return 0;
}

static int notes() {
    using namespace quickmenu;
    CHECK(note_scale(1280, 720, 20, 18) == 3 && note_scale(640, 720, 320, 18) == 1);
    Picture p;
    p.panel(320, 240, 8, 8, 1);
    // Half the source is opaque. Box reduction rounds down before blending.
    paint_glyph(p, 2, 2, 2, 2, 2, 2, kTitle, [](int x, int) { return x * 255; });
    CHECK(p.rgba[18] == 0xea447387u && p.rgba[27] == p.rgba[18] && p.rgba[20] == kPanel);
    paint_glyph(p, -1, 0, 2, 2, 1, 1, kTitle, [](int x, int y) { return (x && !y) ? 255 : 0; });
    CHECK(p.rgba[0] == kTitle && p.rgba[1] == kFrame && p.rgba[8] == kFrame);
    return 0;
}

int main() { return profiles() || controller() || notes(); }
