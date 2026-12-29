#pragma once

#include "native_button_state.hpp"
#include "sdl_input_events.hpp"
#include <SDL.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace desktop_input {

// One physical event can drive an ordered command stream as well as a poll.
// Keep a short tap visible to every SDL poll until the guest frame advances.
template<int Count>
class WindowButtons {
public:
    enum class Change { press, release, tap };
    using EventSink = std::function<bool(int, Change, unsigned)>;

    bool focused() const { return focused_; }
    bool owns(const SDL_Event &event) const { return event_window(event) == id_; }

protected:
    bool bind_window(SDL_Window *window) {
        window_ = window;
        id_ = window ? SDL_GetWindowID(window) : 0;
        return window && SDL_GetKeyboardFocus() == window;
    }

    bool focus_changed(bool focused) {
        if (focused == focused_) return false;
        focused_ = focused;
        return true;
    }

    static void focus_event(Uint8 event, auto set_focus) {
        if (event == SDL_WINDOWEVENT_FOCUS_LOST || event == SDL_WINDOWEVENT_MINIMIZED || event == SDL_WINDOWEVENT_CLOSE)
            set_focus(false);
        else if (event == SDL_WINDOWEVENT_FOCUS_GAINED) set_focus(true);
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

    EventSink event_sink_;
    SDL_Window *window_{};
    Uint32 id_{};
    bool focused_{};
    std::array<ButtonState, Count> slots_{};
    std::vector<int> active_inputs_;
};

} // namespace desktop_input
