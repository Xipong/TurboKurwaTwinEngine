#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace keymap {

struct Config;

// The physical controls have stable indices in the host action stream.
// Adapters may append their own actions after Help.
enum Action {
    DpadUp, DpadDown, DpadLeft, DpadRight,
    LeftUp, LeftDown, LeftLeft, LeftRight,      // left stick, pushed all the way
    RightUp, RightDown, RightLeft, RightRight,  // right stick, pushed all the way
    Cross, Circle, Square, Triangle,
    L1, R1, L2, R2, L3, R3,
    Start, Select,
    Help,
};

constexpr auto action_names(auto... extra) {
    return std::array{"dpad_up", "dpad_down", "dpad_left", "dpad_right",
                      "left_up", "left_down", "left_left", "left_right",
                      "right_up", "right_down", "right_left", "right_right",
                      "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2",
                      "l3", "r3", "start", "select", "help", extra...};
}

template<std::size_t Actions>
struct Bindings {
    std::vector<int> inputs[Actions];
    int look = -1; // No explicit picture setting in keys.ini.
    bool operator==(const Bindings &) const = default;

    bool uses(int input, int except = -1) const {
        for (std::size_t i = 0; i < Actions; ++i)
            if (int(i) != except && std::find(inputs[i].begin(), inputs[i].end(), input) != inputs[i].end())
                return true;
        return false;
    }

    // Replace only the first keyboard slot, promoting an alternate in place.
    // A profile may start with mouse bindings or contain no keys at all.
    bool replace_primary_key(int action, int key, int scancode_count) {
        if (action < 0 || std::size_t(action) >= Actions || key <= 0 || key >= scancode_count || uses(key, action))
            return false;
        auto &keys = inputs[action];
        const auto first = std::find_if(keys.begin(), keys.end(), [=](int k) { return k < scancode_count; });
        const auto existing = std::find(keys.begin(), keys.end(), key);
        if (existing != keys.end()) std::iter_swap(first, existing);
        else if (first == keys.end()) keys.insert(keys.begin(), key);
        else *first = key;
        return true;
    }

    // Replace the entire set. Displaced rows outside the editable prefix
    // lose the input but cannot acquire the edited action's old bindings.
    std::vector<int> swap_input(int action, int input, int editable_count) {
        if (action < 0 || action >= editable_count || std::size_t(action) >= Actions) return {};
        const auto &current = inputs[action];
        if (current.size() == 1 && current.front() == input) return {};
        auto moved = std::exchange(inputs[action], std::vector{input});
        std::erase(moved, input);
        std::vector changed{action};
        for (std::size_t i = 0; i < Actions; ++i) {
            auto &keys = inputs[i];
            if (int(i) == action || !std::erase(keys, input)) continue;
            if (int(i) < editable_count)
                for (int k : moved)
                    if (std::find(keys.begin(), keys.end(), k) == keys.end()) keys.push_back(k);
            changed.push_back(int(i));
        }
        return changed;
    }

    template<std::size_t Inputs>
    std::bitset<Actions> resolve(const std::bitset<Inputs> &state) const {
        std::bitset<Actions> down;
        if (state.none()) return down;
        for (std::size_t action = 0; action < Actions; ++action) {
            for (int input : inputs[action]) {
                if (input > 0 && std::size_t(input) < Inputs && state.test(input)) {
                    down.set(action);
                    break;
                }
            }
        }
        return down;
    }
};

// The two sticks use axes. Only these 16 actions reach the digital wire.
inline constexpr Action pad_order[] = {Select, L3, R3, Start, DpadUp, DpadRight, DpadDown, DpadLeft,
                                       L2, R2, L1, R1, Triangle, Circle, Cross, Square};

consteval std::uint16_t pad_bit(Action action) {
    for (unsigned bit = 0; bit < std::size(pad_order); ++bit)
        if (pad_order[bit] == action) return 1u << bit;
    return 0;
}

inline std::uint16_t pad_buttons(const auto &down) {
    std::uint16_t mask = 0;
    for (unsigned bit = 0; bit < std::size(pad_order); ++bit)
        if (down.test(pad_order[bit])) mask |= 1u << bit;
    return mask;
}

// An input is a number: a keyboard scancode (SDL's, below 512: the key by its place on the keyboard), or one of these.
constexpr int kMouseLeft = 1000, kMouseMiddle = 1001, kMouseRight = 1002, kMouseX1 = 1003, kMouseX2 = 1004;
constexpr int kWheelUp = 1010, kWheelDown = 1011;

// The picture looks the F2 key goes through. The number is also the video option bits (ps2/video.hpp): bit 0 smooth edges, bit 1 soft, bit 2 sharp (look 4: cubic enlargement + light sharpening; look 5 = sharp + smooth edges).
constexpr int kLookCount = 6;
constexpr int kDefaultLook = 5;
const char *look_name(int look);           // "Soft + smooth edges", for the title and the key card
const char *look_word(int look);           // the word written in keys.ini
// keys.ini text with its 'look' line set to `look` (other lines untouched; the line is added at the end when missing)
std::string with_look(const std::string &file_text, int look);

const char *action_name(int action);  // the word used in keys.ini

std::string keys_text(const Config &config, int action);   // "Left Mouse", "Space, Enter, Keypad Enter", "none"
// keys.ini text with the line of `action` set to the keys in `config` (other lines, comments included, untouched; the line is added at the end when missing)
std::string with_inputs(const std::string &file_text, int action, const std::vector<int> &inputs);

// Commit the selected lines together, retaining all unrelated user settings.
std::string edited_file_text(std::string text, const Config &effective, const std::vector<int> &changed);

Config defaults();

// Reads the text of a key file on top of `config` (which starts as defaults()). Every problem becomes a line in `problems`; the
// line it is about is ignored, the rest still counts.
void parse(const std::string &text, Config &config, std::vector<std::string> &problems);

std::string input_name(int input);              // "Left Shift", "Left Mouse"
std::string default_file_text();                // keys.ini as written on the first start
std::string card_text(const Config &config);    // the lines of the key card
// Each host reserves the shortcuts it actually consumes.
bool is_reserved(int input);

}  // namespace keymap
