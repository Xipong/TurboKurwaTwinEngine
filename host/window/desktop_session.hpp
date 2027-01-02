#pragma once

#include "window/desktop_buttons.hpp"
#include "ps2/video_geometry.hpp"

namespace desktop_input {

// A plain binding surface also accepts windowless script events (ID 0).
// A native pointer surface instead supplies its own ownership check, fit,
// publication and retirement hooks on top of the same WindowButtons state.
class MappedSurface : public WindowButtons<keymap::kWheelDown + 1> {
public:
    auto sample(std::uint64_t frame) { return sample_buttons(frame); }
protected:
    static constexpr bool tracks_pointer = false;
    void retire_inputs(bool forget_held) { retire_buttons(forget_held); }
    void publish_environment(bool wide, bool allowed) {
        update_viewport(wide, allowed, [](int w, int h, bool widescreen) {
            return ps2::native_video::fit(w, h, widescreen);
        });
    }
};

// SDL owner only. Refresh geometry before delivering an event, never between
// the pointer's ownership decision and the fallback mouse-button mapping.
template<class Surface>
class DesktopSession : public Surface {
public:
    using Surface::publish_environment;
    void bind(SDL_Window *window) { set_focus(this->bind_window(window)); }
    void set_focus(bool focused) {
        if (this->focus_changed(focused)) this->retire_inputs(true);
    }
    void suppress() { this->retire_inputs(false); }

    void handle(const SDL_Event &event, bool allowed, bool wide, std::uint64_t frame = 0) {
        if (!this->owns(event)) return;
        if constexpr (Surface::tracks_pointer) {
            // High-rate motion can reuse the last poll's fitted rectangle,
            // except across a change of scene geometry or input ownership.
            const auto &view = this->viewport_;
            if (event.type != SDL_MOUSEMOTION || !view.revision || view.wide != wide || view.allowed != allowed)
                publish_environment(wide, allowed);
        } else if (event.type == SDL_WINDOWEVENT || event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEWHEEL) {
            publish_environment(wide, allowed);
        }
        this->route_buttons(event, allowed, [this](bool gained) { set_focus(gained); }, [&] {
            if constexpr (Surface::tracks_pointer) return this->route_pointer(event, allowed, frame);
            else return false;
        });
    }
};

} // namespace desktop_input
