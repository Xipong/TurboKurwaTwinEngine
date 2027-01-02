#pragma once

#include "input/analog.hpp"
#include <cstdlib>
#include <string>
#include <string_view>

namespace host_input {

struct MouseProfile {
    enum class Stick { off, left, right } stick{};
    int invert{}; // bit 0: X, bit 1: Y
    double speed = 1.0, deadzone{};
    bool operator==(const MouseProfile &) const = default;

    bool enabled() const { return stick != Stick::off; }

    // keys.ini normalizes symbolic values but numeric values must retain
    // signs and decimal points. Reject malformed lines without mutation.
    bool parse(std::string_view name, const std::string &value, auto normalize, const auto &bad) {
        if (name == "mousestick" || name == "mouseinvert") {
            const auto v = normalize(value);
            const bool off = v == "off" || v == "no" || v == "none" || v == "0";
            if (name == "mousestick") {
                if (off) stick = Stick::off;
                else if (v == "left") stick = Stick::left;
                else if (v == "right") stick = Stick::right;
                else bad("mouse_stick is off, left or right, ignored");
            } else {
                if (off) invert = 0;
                else if (v == "x") invert = 1;
                else if (v == "y") invert = 2;
                else if (v == "both" || v == "xy") invert = 3;
                else bad("mouse_invert is off, x, y or both, ignored");
            }
            return true;
        }
        if (name != "mousedeadzone" && name != "mousespeed") return false;
        char *tail = nullptr;
        const double v = std::strtod(value.c_str(), &tail);
        if (name == "mousedeadzone") {
            if (value.empty() || *tail || !(v >= 0 && v <= 90)) bad("mouse_deadzone is a number from 0 to 90 (percent), ignored");
            else deadzone = v / 100.0;
        } else {
            if (value.empty() || *tail || !(v >= 0.1 && v <= 10.0)) bad("mouse_speed is a number from 0.1 to 10, ignored");
            else speed = v;
        }
        return true;
    }

    // Keyboard axes take priority independently; a horizontal key does not
    // prevent the mouse from driving the vertical axis of the same stick.
    void merge(MouseStick &motion, std::uint32_t now, std::uint8_t &lx, std::uint8_t &ly,
               std::uint8_t &rx, std::uint8_t &ry) const {
        if (!enabled()) return;
        const auto [mx, my] = motion.sample(now, speed, invert, deadzone);
        auto &x = stick == Stick::left ? lx : rx;
        auto &y = stick == Stick::left ? ly : ry;
        if (x == 128) x = mx;
        if (y == 128) y = my;
    }
};

} // namespace host_input
