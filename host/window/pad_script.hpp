#pragma once

#include "virtual_pad.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace host_input {
// PS2_PAD_SCRIPT replays steps before the SDL event pump, in game frame order.
//   <frame> plug|unplug <pad>                    select virtual pad 0..3
//   <frame> button <pad> <SDL name> <frames>
//   <frame> axis <pad> <SDL name> <value> <frames>
//   <frame> key 0 <SDL scancode name> <frames>   windowless tests only
class PadScript {
public:
    enum class Mode { windowed, windowless };

    // SDL stores pointers into pads_ for the lifetime of each virtual joystick.
    PadScript() = default;
    PadScript(const PadScript &) = delete;
    PadScript &operator=(const PadScript &) = delete;

    bool empty() const { return steps_.empty(); }

    void clear() {
        for (auto &pad : pads_) {
            detach_virtual_pad(pad.joystick);
            pad.low = pad.high = 0;
        }
        steps_.clear();
        holds_.clear();
        next_ = 0;
    }

    void load(const std::string &path, Mode mode) {
        std::FILE *f = ps2::os::open(path, "r");
        if (!f) {
            std::fprintf(stderr, "[pad] cannot read %s\n", path.c_str());
            return;
        }
        clear();
        char line[256];
        int number = 0;
        while (std::fgets(line, sizeof line, f)) {
            ++number;
            char what[32] = {}, name[32] = {};
            unsigned long long frame = 0, frames = 0;
            int pad = 0, value = 0;
            if (line[0] == '#') continue;
            const int fields = std::sscanf(line, "%llu %31s %d %31s", &frame, what, &pad, name);
            if (fields <= 0) continue;
            Step step;
            step.frame = frame;
            step.pad = pad;
            const std::string w = what;
            bool ok = fields >= 3 && pad >= 0 && pad < 4;
            if (ok && (w == "plug" || w == "unplug")) step.kind = w == "plug" ? Step::kPlug : Step::kUnplug;
            else if (ok && mode == Mode::windowless && w == "key" && pad == 0 && std::sscanf(line, "%*u %*s %*d %*s %llu", &frames) == 1) {
                step.kind = Step::kKey;
                step.control = SDL_GetScancodeFromName(name);
                ok = step.control != SDL_SCANCODE_UNKNOWN && frames > 0;
            } else if (ok && w == "button" && std::sscanf(line, "%*u %*s %*d %*s %llu", &frames) == 1) {
                step.kind = Step::kButton;
                step.control = SDL_GameControllerGetButtonFromString(name);
                ok = step.control != SDL_CONTROLLER_BUTTON_INVALID;
            } else if (ok && w == "axis" && std::sscanf(line, "%*u %*s %*d %*s %d %llu", &value, &frames) == 2) {
                step.kind = Step::kAxis;
                step.control = SDL_GameControllerGetAxisFromString(name);
                step.value = value;
                ok = step.control != SDL_CONTROLLER_AXIS_INVALID;
            } else ok = false;
            if (!ok) {
                std::fprintf(stderr, "[pad] %s line %d is not a step: %s", path.c_str(), number, line);
                continue;
            }
            step.frames = frames;
            steps_.push_back(step);
        }
        std::fclose(f);
        std::stable_sort(steps_.begin(), steps_.end(), [](const Step &a, const Step &b) { return a.frame < b.frame; });
        std::fprintf(stderr, "[pad] playing %zu steps from %s on virtual controllers\n", steps_.size(), path.c_str());
    }

    void play() {
        const std::uint64_t now = ps2::frames_run();
        for (auto h = holds_.begin(); h != holds_.end();) {
            if (now < h->until) {
                ++h;
                continue;
            }
            if (h->kind == Step::kKey) script_key(h->control, false);
            else if (SDL_Joystick *j = pads_[h->pad].joystick) {
                if (h->kind == Step::kAxis) SDL_JoystickSetVirtualAxis(j, h->control, raw_axis(h->control, 0));
                else SDL_JoystickSetVirtualButton(j, h->control, SDL_RELEASED);
            }
            h = holds_.erase(h);
        }
        for (; next_ < steps_.size() && steps_[next_].frame <= now; ++next_) {
            const Step &s = steps_[next_];
            if (s.kind == Step::kPlug || s.kind == Step::kUnplug) {
                plug_virtual(s.pad, s.kind == Step::kPlug);
                continue;
            }
            if (s.kind == Step::kKey) {
                script_key(s.control, true);
            } else if (SDL_Joystick *j = pads_[s.pad].joystick) {
                if (s.kind == Step::kAxis) SDL_JoystickSetVirtualAxis(j, s.control, raw_axis(s.control, s.value));
                else SDL_JoystickSetVirtualButton(j, s.control, SDL_PRESSED);
            } else {
                std::fprintf(stderr, "[pad] frame %llu: virtual controller %d is not plugged in\n", static_cast<unsigned long long>(now), s.pad);
                continue;
            }
            holds_.push_back(Hold{now + s.frames, s.pad, s.control, s.kind});
        }
    }

private:
    struct Step {
        enum Kind { kPlug, kUnplug, kButton, kAxis, kKey };
        std::uint64_t frame = 0, frames = 0;
        Kind kind = kPlug;
        int pad = 0, control = 0, value = 0;
    };

    struct Hold {
        std::uint64_t until = 0;
        int pad = 0, control = 0;
        Step::Kind kind = Step::kButton;
    };

    struct VirtualPad {
        int number;
        SDL_Joystick *joystick = nullptr;
        Uint16 low = 0, high = 0;
    };

    std::vector<Step> steps_;
    std::vector<Hold> holds_;
    std::size_t next_ = 0;
    VirtualPad pads_[4]{{0}, {1}, {2}, {3}};

    static int SDLCALL virtual_rumble(void *user, Uint16 low, Uint16 high) {
        auto &v = *static_cast<VirtualPad *>(user);
        if (low != v.low || high != v.high)
            std::fprintf(stderr, "[pad] frame %llu virtual controller %d rumbles: low %u high %u\n", static_cast<unsigned long long>(ps2::frames_run()), v.number, low, high);
        v.low = low;
        v.high = high;
        return 0;
    }

    static Sint16 raw_axis(int control, int value) {
        // the game controller layer maps a trigger's whole joystick range onto 0..32767, so a trigger at rest is the joystick minimum
        if (control == SDL_CONTROLLER_AXIS_TRIGGERLEFT || control == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
            return virtual_trigger_axis(value);
        return static_cast<Sint16>(std::clamp(value, -32768, 32767));
    }

    void plug_virtual(int n, bool on) {
        VirtualPad &v = pads_[n];
        if (on == (v.joystick != nullptr)) return;
        if (!on) {
            detach_virtual_pad(v.joystick);
            return;
        }
        static constexpr const char *names[] = {"ps2run virtual controller 0", "ps2run virtual controller 1",
                                                 "ps2run virtual controller 2", "ps2run virtual controller 3"};
        v.joystick = attach_virtual_pad(names[n], &v, virtual_rumble);
        if (!v.joystick)
            std::fprintf(stderr, "[pad] cannot attach virtual controller %d: %s\n", n, SDL_GetError());
    }

    // Only script-local, no OS window or system input injection.
    static void script_key(int code, bool down) {
        SDL_Event e{};
        e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
        e.key.keysym.scancode = static_cast<SDL_Scancode>(code);
        SDL_PushEvent(&e);
    }
};
} // namespace host_input
