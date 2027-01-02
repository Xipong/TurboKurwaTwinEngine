#pragma once

#include "native_button_state.hpp"
#include "ps2/pad_presses.hpp"
#include <array>
#include <cstdint>

namespace host_input {
// New connections, focus recovery and binding capture require a neutral
// physical sample before fresh input can reach the game.
class PortGate {
public:
    bool blocked() const noexcept { return blocked_; }
    void suspend() noexcept { blocked_ = true; }
    bool deliver(bool game_allowed, bool controls_neutral) noexcept {
        if (!game_allowed) { suspend(); return false; }
        if (!blocked_) return true;
        if (controls_neutral) blocked_ = false;
        return false;
    }
private:
    bool blocked_{};
};
inline bool neutral(std::uint16_t pressed, std::uint8_t lx, std::uint8_t ly,
                    std::uint8_t rx, std::uint8_t ry) {
    // Same ~8000 raw-axis neutral band as prompt hysteresis, not exact
    // center: real sticks jitter and rarely rest at precisely 32768/256.
    const auto centered=[](std::uint8_t v) { return v >= 97 && v <= 159; };
    return !pressed && centered(lx) && centered(ly) && centered(rx) && centered(ry);
}

// SDL may deliver both edges of a short press before the next game frame.
// Keep the same frame lifetime as keyboard buttons instead of losing that
// press when SDL_GameControllerGetButton already reports its released state.
// The caller owns the device identity and physical release gate.
class ControllerButtons {
public:
    void event(std::uint16_t mask, bool down, bool allowed) {
        for (unsigned bit = 0; bit < buttons_.size(); ++bit) {
            if (!(mask & (1u << bit))) continue;
            if (down) press(bit, allowed);
            else buttons_[bit].release();
        }
    }
    // Use the state at this event, not SDL's final snapshot after a
    // queued press and release. Suppression revokes pulses, not held identity.
    std::uint16_t held() const {
        std::uint16_t result = 0;
        for (unsigned bit = 0; bit < buttons_.size(); ++bit)
            if (buttons_[bit].held()) result |= std::uint16_t(1u << bit);
        return result;
    }
    std::uint16_t sample(std::uint16_t physical, std::uint64_t frame, bool allowed,
                         ps2::ControllerPresses *batch = nullptr) {
        std::uint16_t pressed = 0;
        for (unsigned bit = 0; bit < buttons_.size(); ++bit) {
            auto &button = buttons_[bit];
            if (physical & (1u << bit)) press(bit, allowed);
            else button.release();
            if (!allowed) button.suppress();
            if (batch ? button.active() : button.sample(frame)) pressed |= std::uint16_t(1u << bit);
        }
        // A mailbox consumer owns pulse lifetime at latch, not at poll.
        if (batch) *batch = allowed ? ps2::ControllerPresses{rises_, pressed, 0, true} : ps2::ControllerPresses{};
        rises_ = {};
        return pressed;
    }
    void suppress() { rises_ = {}; for (auto &button : buttons_) button.suppress(); }
    void reset() { buttons_ = {}; rises_ = {}; }
private:
    void press(unsigned bit, bool allowed) {
        if (allowed && !buttons_[bit].held() && rises_[bit] != 255) ++rises_[bit];
        buttons_[bit].press(allowed);
    }
    std::array<std::uint8_t, 16> rises_{};
    std::array<desktop_input::ButtonState, 16> buttons_{};
};
} // namespace host_input
