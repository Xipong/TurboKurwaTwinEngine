#include "pad_port.hpp"
#include "input/analog.hpp"

int main() {
    host_input::PortGate ports[2], devices[2];
    host_input::ControllerButtons edges[2];
    const host_input::PadPort first(0, ports, devices, edges), second(1, ports, devices, edges);
    const ps2::PadSample idle{.connected = true};
    constexpr std::uint16_t key = 1u << 3, tap = 1u << 13, pedal = 1u << 14;
    int desktop_reads = 0;
    bool driving = true;
    const auto keyboard = [&](std::uint16_t &mask, std::uint8_t &lx, std::uint8_t &ly,
                              std::uint8_t &rx, std::uint8_t &ry) {
        ++desktop_reads;
        if (driving) { mask = key; lx = 15; ly = 25; rx = 35; ry = 45; }
    };
    struct Device { bool ready{}; std::uint16_t buttons{}; };
    const auto absent = [](auto &, auto &, bool, ps2::PadSample &) { return Device{}; };
    auto result = first.poll(false, true, keyboard, absent);
    if (!result.delivered || !result.sample.connected || result.controller_ready || result.sample.buttons != key ||
        result.sample.axes != std::array<std::uint8_t, 4>{35, 45, 15, 25}) return 1;
    if (second.poll(false, true, keyboard, absent).sample != ps2::PadSample{} || desktop_reads != 1) return 2;

    // Replace a device after a short press. Suppress its pulse, not the keyboard
    // or a pending press on the other port. A blocked DOWN still has an UP.
    first.button(tap, true, true);
    first.button(tap, false, true);
    second.button(key, true, true);
    first.device_changed();
    if (first.accepts_events(true) || !second.accepts_events(true) || edges[1].held() != key) return 3;
    first.button(tap, true, true);
    if (edges[0].held() != tap) return 4;
    first.button(tap, false, true);
    if (edges[0].held() || edges[0].sample(0, 9, true)) return 5;
    const auto release = [](auto &device, auto &, bool, ps2::PadSample &) {
        device.deliver(true, true);
        return Device{};
    };
    result = first.poll(true, true, keyboard, release);
    if (!first.accepts_events(true) || result.controller_ready || result.sample.buttons != key) return 6;

    std::uint64_t frame = 10;
    std::uint16_t physical = pedal;
    bool pulses_allowed = false;
    const auto controller = [&](auto &, auto &buttons, bool allowed, ps2::PadSample &sample) {
        pulses_allowed = allowed;
        sample.buttons |= physical | buttons.sample(0, frame, allowed);
        if (physical & pedal) sample.cross = 23;
        return Device{true, physical};
    };
    first.button(tap, true, true);
    first.button(tap, false, true);
    for (int i = 0; i < 2; ++i) {
        result = first.poll(true, true, keyboard, controller);
        if (!result.delivered || !result.controller_ready || !pulses_allowed || result.physical != pedal ||
            result.sample.buttons != (key | tap | pedal) || result.sample.pressure(6) != 23) return 7;
    }
    ++frame;
    if (first.poll(true, true, keyboard, controller).sample.buttons != (key | pedal)) return 8;

    // Capture disallows delivery but still polls hardware. Held pedals and a
    // non-neutral keyboard axis must each prevent a premature focus recovery.
    result = first.poll(true, false, keyboard, controller);
    if (result.delivered || result.rearmed || result.sample != idle || pulses_allowed || result.physical != pedal) return 9;
    driving = false;
    result = first.poll(true, true, keyboard, controller);
    if (result.delivered || result.rearmed || result.sample != idle || pulses_allowed) return 10;
    physical = 0;
    std::uint8_t x = 96;
    const auto steer = [&](auto &, auto &lx, auto &, auto &, auto &) { lx = x; };
    result = first.poll(true, true, steer, controller);
    if (result.delivered || result.rearmed || result.sample != idle || first.accepts_events(true)) return 11;
    x = 97;
    result = first.poll(true, true, steer, controller);
    if (result.delivered || !result.rearmed || result.sample != idle || pulses_allowed || !first.accepts_events(true)) return 12;
    result = first.poll(true, true, steer, controller);
    if (!result.delivered || result.rearmed || result.sample.axes[2] != 97 || !pulses_allowed) return 13;
    if (second.poll(true, false, keyboard, controller).sample != idle) return 14;
    if (second.poll(false, false, keyboard, absent).sample.connected || !first.accepts_events(true)) return 15;

    // Loss and regain in the same event drain must cancel an unpolled tap.
    second.poll(true, true, keyboard, controller);
    first.button(tap, true, true);
    first.button(tap, false, true);
    second.button(key, true, true);
    host_input::PadPort::suspend_all(ports, edges);
    if (first.accepts_events(true) || second.accepts_events(true) || devices[0].blocked() || devices[1].blocked()) return 16;
    if (edges[0].sample(0, frame, true) || edges[1].held() != key || edges[1].sample(key, frame, true)) return 17;

    // Both halves of a signed axis must reach their respective end stops.
    if (host_input::rescaled_axis(-32768, 20) != 0 || host_input::rescaled_axis(32767, 20) != 255 ||
        host_input::rescaled_axis(-6553, 20) != 128 || host_input::rescaled_axis(6553, 20) != 128 ||
        host_input::rescaled_axis(-19661, 20) != 64 || host_input::rescaled_axis(19660, 20) != 192) return 18;

    // Relative motion is accumulated once per time slice, not once per poll.
    // Crossing a 32-bit millisecond wrap must not change the interval.
    host_input::MouseStick mouse;
    mouse.sample(0xfffffff8u, 1, 0, 0);
    mouse.move(8, -16);
    mouse.move(8, -16);
    using Axes = std::array<std::uint8_t, 2>;
    if (mouse.sample(7, 1, 0, 0) != Axes{128, 128} || mouse.sample(8, 1, 0, 0) != Axes{158, 68} ||
        mouse.sample(8, 1, 3, 0) != Axes{98, 188} || mouse.sample(24, 1, 0, 0) != Axes{143, 98}) return 19;
    mouse.move(100, 100);
    mouse.reset();
    if (mouse.sample(40, 1, 0, .5) != Axes{128, 128}) return 20;
    mouse.move(2, -200);
    if (mouse.sample(56, 1, 0, .5) != Axes{195, 0}) return 21;
    // Two complete controller taps precede a poll. A poll is not a guest latch.
    host_input::ControllerButtons digital;
    for (int i = 0; i < 2; ++i) {
        digital.event(tap, true, true);
        digital.event(tap, false, true);
    }
    ps2::ControllerLatch latch;
    ps2::ControllerPresses batch;
    digital.sample(0, 0, true, &batch);
    const auto tick = [&](std::uint16_t expected, unsigned dirty, ps2::PadSample base = {},
                          unsigned pressure = 0) {
        ps2::PadSample pads[]{base, idle};
        unsigned apply = 0;
        latch.adjust(pads, apply);
        return pads[0].buttons == expected && apply == dirty && pads[0].pressure(6) == pressure;
    };
    // EE can latch after sampling but before the window publishes the batch.
    if (!tick(0, 0)) return 22;
    latch.publish(0, batch);
    digital.sample(0, 1, true, &batch);
    latch.publish(0, batch);
    for (unsigned i = 0; i < 4; ++i)
        if (!tick(i % 2 ? 0 : tap, 1)) return 23;
    if (!tick(0, 0)) return 24;
    // An overlapping analog source retains its exact pressure on release.
    auto gas = idle;
    gas.buttons = pedal;
    gas.cross = 23;
    batch.other = pedal;
    batch.rises[14] = 2;
    latch.publish(0, batch);
    if (!tick(pedal, 1, gas, 255) || !tick(pedal, 1, gas, 23)) return 25;
    latch.publish(0, {});
    if (!tick(pedal, 0, gas, 23)) return 26;
    ps2::PadPressQueue<3> queue;
    if (!queue.push(0, 1, tap) || !queue.push(0, 1, tap) || !queue.push(1, 2, key) ||
        queue.push(1, 2, key)) return 27;
    queue.revoke(0, 1);
    if (queue.latch({}) != std::array<std::uint16_t, 2>{0, key}) return 28;
    // Focus/capture suppression keeps physical identity, not permission.
    // A neighbouring button can still deliver a fresh press independently.
    digital.event(tap, true, true);
    digital.suppress();
    if (digital.sample(tap, 2, true, &batch) || batch.held || batch.rises[13] || digital.held() != tap) return 29;
    digital.event(key, true, true);
    if (digital.sample(tap | key, 3, true, &batch) != key || batch.held != key ||
        batch.rises[13] || batch.rises[3] != 1) return 30;
    digital.sample(tap, 4, false, &batch);
    if (batch.ready || digital.sample(tap, 5, true, &batch) || batch.held || batch.rises[13]) return 31;
    digital.sample(0, 6, true, &batch);
    if (digital.sample(tap, 7, true, &batch) != tap || batch.held != tap || batch.rises[13] != 1) return 32;
    // A rapid re-press becomes a hold. Its release gap must neither drop
    // the other source nor replace that source's pressure with a digital 255.
    batch = {.held = pedal, .other = pedal, .ready = true};
    batch.rises[14] = 1;
    latch.publish(0, batch);
    if (!tick(pedal, 1, gas, 255)) return 33;
    latch.publish(0, batch);
    if (!tick(pedal, 1, gas, 23) || !tick(pedal, 1, gas, 255) || !tick(pedal, 0, gas, 255)) return 34;
    return 0;
}
