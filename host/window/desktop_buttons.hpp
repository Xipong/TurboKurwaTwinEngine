#pragma once

#include "input/client_viewport.hpp"
#include "native_button_state.hpp"
#include "sdl_input_events.hpp"
#include <SDL.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace desktop_input {

inline bool loses_focus(Uint8 event) {
    return event == SDL_WINDOWEVENT_FOCUS_LOST || event == SDL_WINDOWEVENT_MINIMIZED || event == SDL_WINDOWEVENT_CLOSE;
}

class WheelMotion {
public:
    void reset() { remainder_ = 0; }
    int steps(const SDL_MouseWheelEvent &e, std::uint64_t owner = 0) {
        // SDL reports both the precise delta and a rounded/accumulated y.
        // Count one stream only, scoped to the current mouse and UI owner.
        if (!e.preciseY) {
            if (!e.y) return 0;
            remainder_ = 0;
            return std::clamp(wheel_vertical(e), -16, 16);
        }
        if (!std::isfinite(e.preciseY)) return 0;
        const double delta = e.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.preciseY : e.preciseY;
        if (owner != owner_ || e.which != mouse_ || remainder_ * delta < 0)
            remainder_ = 0;
        mouse_ = e.which;
        owner_ = owner;
        const auto total = std::clamp(remainder_ + delta, -16.0, 16.0);
        const int steps = int(total + std::copysign(1e-6, total));
        remainder_ = std::abs(total - steps) < 1e-6 ? 0 : total - steps;
        return steps;
    }
private:
    double remainder_{};
    std::uint64_t owner_{};
    Uint32 mouse_{};
};

// One physical event can drive an ordered command stream as well as a poll.
// Keep a short tap visible to every SDL poll until the guest frame advances.
template<int Count>
class WindowButtons {
public:
    enum class Change { press, release, tap };
    using EventSink = std::function<bool(int, Change, unsigned)>;

    bool mouse_held(Uint8 button) const { return slots_[mouse_input(button)].held(); }
    bool focused() const { return focused_; }
    bool owns(const SDL_Event &event) const { return event_window(event) == id_; }

protected:
    bool bind_window(SDL_Window *window) {
        window_ = window;
        id_ = window ? SDL_GetWindowID(window) : 0;
        return window && SDL_GetKeyboardFocus() == window;
    }

    bool update_viewport(bool widescreen, bool game_allowed, auto fit_pixels) {
        WindowGeometry next;
        if (window_) {
            SDL_GetWindowSize(window_, &next.width, &next.height);
            SDL_GetWindowSizeInPixels(window_, &next.pixels_w, &next.pixels_h);
        }
        if (!viewport_.update(next, widescreen, game_allowed, fit_pixels)) return false;
        // A wheel fraction belongs to the previous drawable or input owner.
        wheel_.reset();
        return true;
    }

    bool focus_changed(bool focused) {
        if (focused == focused_) return false;
        focused_ = focused;
        return true;
    }

    // Called after the owner has refreshed its viewport. A pointer surface
    // can claim a click or wheel before gameplay's fitted-scene gate. Always
    // let it finish a drag before retiring the physical button, even on loss
    // of focus or during capture. Motion first recovers any missed releases.
    void route_buttons(const SDL_Event &e, bool allowed, auto set_focus, auto pointer) {
        if (e.type == SDL_WINDOWEVENT) {
            const auto event = e.window.event;
            if (event == SDL_WINDOWEVENT_LEAVE) {
                wheel_.reset();
                pointer();
            }
            if (loses_focus(event)) set_focus(false);
            else if (event == SDL_WINDOWEVENT_FOCUS_GAINED) set_focus(true);
            return;
        }
        if (handle_key(e, allowed)) return;
        if (e.type == SDL_MOUSEBUTTONUP) {
            pointer();
            release(mouse_input(e.button.button));
            return;
        }
        if (!focused_) return;
        if (e.type == SDL_MOUSEMOTION) {
            recover_mouse_releases(e.motion.state);
            if (allowed) pointer();
        } else if (e.type == SDL_MOUSEBUTTONDOWN) {
            const int input = mouse_input(e.button.button);
            if (!input || slots_[input].held()) return;
            if (allowed && pointer()) return;
            press(input, allowed && viewport_.contains(e.button.x, e.button.y));
        } else if (e.type == SDL_MOUSEWHEEL && allowed && !pointer()) {
            if (!viewport_.contains(e.wheel.mouseX, e.wheel.mouseY)) wheel_.reset();
            else wheel_taps(wheel_.steps(e.wheel));
        }
    }

    // Key releases retire held identities even after a capture took focus.
    // Escape has a dedicated route in hosts where it cannot be rebound.
    bool handle_key(const SDL_Event &event, bool allowed) {
        if (event.type == SDL_KEYUP) {
            release(event.key.keysym.scancode);
            return true;
        }
        if (event.type != SDL_KEYDOWN) return false;
        const auto key = event.key.keysym.scancode;
        if (focused_ && !event.key.repeat && (key == SDL_SCANCODE_ESCAPE || !keymap::is_reserved(key)))
            press(key, allowed);
        return true;
    }

    void recover_mouse_releases(Uint32 held) {
        // A release outside the client may never have reached our window.
        for (Uint8 button = SDL_BUTTON_LEFT; button <= SDL_BUTTON_X2; ++button)
            if (!(held & SDL_BUTTON(button)) && mouse_held(button)) release(mouse_input(button));
    }

    void wheel_taps(int steps) {
        if (steps) tap(steps > 0 ? keymap::kWheelUp : keymap::kWheelDown, 0, unsigned(std::abs(steps)));
    }

    std::bitset<Count> sample_buttons(std::uint64_t frame) {
        std::bitset<Count> out;
        if (!focused_) return out;
        std::erase_if(active_inputs_, [&](int input) {
            auto &button = slots_[input];
            if (button.sample(frame)) out.set(input);
            return !button.held() && !button.pulse();
        });
        return out;
    }

    void retire_buttons(bool forget_held) {
        wheel_.reset();
        for (int input : active_inputs_) {
            auto &button = slots_[input];
            if (button.active() && event_sink_) event_sink_(input, Change::release, 1);
            if (forget_held) button.reset();
            else button.suppress();
        }
        if (forget_held) active_inputs_.clear();
    }
    void track(int input) {
        if (std::find(active_inputs_.begin(), active_inputs_.end(), input) == active_inputs_.end())
            active_inputs_.push_back(input);
    }
    void deliver(int input, Change change, unsigned count = 1) {
        if (event_sink_ && !event_sink_(input, change, count)) {
            // The aggregate stick sample must observe the same reset as the
            // action stream. Held keys stay blocked until physical release.
            for (int active : active_inputs_) slots_[active].suppress();
        }
    }
    void press(int input, bool allowed) {
        if (input <= 0 || input >= Count) return;
        const bool fresh = !slots_[input].held();
        if (fresh) track(input);
        slots_[input].press(allowed);
        if (fresh && allowed) deliver(input, Change::press);
    }
    void release(int input) {
        if (input <= 0 || input >= Count) return;
        const bool active = slots_[input].active();
        slots_[input].release();
        if (active) deliver(input, Change::release);
    }
    void tap(int input, std::uint64_t generation = 0, unsigned count = 1) {
        track(input);
        slots_[input].tap(generation);
        deliver(input, Change::tap, count);
    }

    InputViewport viewport_;
    WheelMotion wheel_;
    EventSink event_sink_;
    SDL_Window *window_{};
    Uint32 id_{};
    bool focused_{};
    std::array<ButtonState, Count> slots_{};
    std::vector<int> active_inputs_;
};

} // namespace desktop_input
