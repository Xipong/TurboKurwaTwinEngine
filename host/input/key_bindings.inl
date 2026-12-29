// Include once from the adapter that defines keymap::Config, kActionNames and action_comment.
// Both parsing and edits resolve names through the same action_number().
#include "input/shortcuts.hpp"
#include <SDL.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <map>
#include <string_view>
#include <utility>

namespace keymap {
namespace {

static_assert(kActionNames.size() == ActionCount);

constexpr int kScancodes = SDL_NUM_SCANCODES;

// Only the bindings identical in both keyboard layouts. The adapter supplies
// its other controls once, without overwriting an inherited profile.
void bind_common_inputs(Config &c) {
    c.inputs[DpadUp] = {SDL_SCANCODE_UP};
    c.inputs[DpadDown] = {SDL_SCANCODE_DOWN};
    c.inputs[DpadLeft] = {SDL_SCANCODE_LEFT};
    c.inputs[DpadRight] = {SDL_SCANCODE_RIGHT};
    c.inputs[LeftLeft] = {SDL_SCANCODE_A};
    c.inputs[LeftRight] = {SDL_SCANCODE_D};
    c.inputs[RightUp] = {SDL_SCANCODE_I};
    c.inputs[RightDown] = {SDL_SCANCODE_K};
    c.inputs[RightLeft] = {SDL_SCANCODE_J};
    c.inputs[RightRight] = {SDL_SCANCODE_L};
    c.inputs[L1] = {SDL_SCANCODE_LSHIFT, kMouseX2};
    c.inputs[R1] = {SDL_SCANCODE_F};
    c.inputs[L2] = {SDL_SCANCODE_Q};
    c.inputs[L3] = {SDL_SCANCODE_X};
    c.inputs[Start] = {SDL_SCANCODE_P};
    c.inputs[Help] = {};
}


std::string squash(const std::string &text) {
    std::string out;
    for (unsigned char c : text)
        if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
    return out;
}

std::string trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

int action_number(const std::string &name) {
    auto key = trim(name);
    for (char &ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (int action = 0; action < ActionCount; ++action)
        if (key == kActionNames[action]) return action;
    return -1;
}

// every name a key or mouse button may be written with, squashed (lower case, letters and digits only) -> input
const std::map<std::string, int> &names() {
    static const std::map<std::string, int> table = [] {
        std::map<std::string, int> t;
        for (int sc = 1; sc < kScancodes; ++sc) {
            const char *name = SDL_GetScancodeName(static_cast<SDL_Scancode>(sc));
            if (name && *name && !squash(name).empty()) t.emplace(squash(name), sc);
        }
        const auto add = [&](const char *name, int input) { t[squash(name)] = input; };
        add("Ctrl", SDL_SCANCODE_LCTRL), add("Control", SDL_SCANCODE_LCTRL), add("Strg", SDL_SCANCODE_LCTRL);
        add("LCtrl", SDL_SCANCODE_LCTRL), add("RCtrl", SDL_SCANCODE_RCTRL);
        add("Shift", SDL_SCANCODE_LSHIFT), add("LShift", SDL_SCANCODE_LSHIFT), add("RShift", SDL_SCANCODE_RSHIFT);
        add("Alt", SDL_SCANCODE_LALT), add("LAlt", SDL_SCANCODE_LALT), add("RAlt", SDL_SCANCODE_RALT);
        add("Enter", SDL_SCANCODE_RETURN), add("Esc", SDL_SCANCODE_ESCAPE), add("Leertaste", SDL_SCANCODE_SPACE);
        add("KPEnter", SDL_SCANCODE_KP_ENTER), add("NumEnter", SDL_SCANCODE_KP_ENTER), add("NumpadEnter", SDL_SCANCODE_KP_ENTER);
        add("Del", SDL_SCANCODE_DELETE), add("Ins", SDL_SCANCODE_INSERT), add("PgUp", SDL_SCANCODE_PAGEUP), add("PgDn", SDL_SCANCODE_PAGEDOWN);
        add("Caps", SDL_SCANCODE_CAPSLOCK), add("Comma", SDL_SCANCODE_COMMA), add("Period", SDL_SCANCODE_PERIOD);
        add("Semicolon", SDL_SCANCODE_SEMICOLON), add("Minus", SDL_SCANCODE_MINUS), add("Plus", SDL_SCANCODE_EQUALS);
        add("Left Mouse", kMouseLeft), add("LMB", kMouseLeft), add("Mouse1", kMouseLeft), add("MouseLeft", kMouseLeft);
        add("Right Mouse", kMouseRight), add("RMB", kMouseRight), add("Mouse2", kMouseRight), add("MouseRight", kMouseRight);
        add("Middle Mouse", kMouseMiddle), add("MMB", kMouseMiddle), add("Mouse3", kMouseMiddle), add("MouseMiddle", kMouseMiddle);
        add("Wheel Click", kMouseMiddle);
        add("Mouse X1", kMouseX1), add("Mouse4", kMouseX1), add("MouseBack", kMouseX1), add("Mouse Side 1", kMouseX1);
        add("Mouse X2", kMouseX2), add("Mouse5", kMouseX2), add("MouseForward", kMouseX2), add("Mouse Side 2", kMouseX2);
        add("Wheel Up", kWheelUp), add("Mouse Wheel Up", kWheelUp), add("Wheel Down", kWheelDown), add("Mouse Wheel Down", kWheelDown);
        return t;
    }();
    return table;
}

bool lookup(const std::string &text, int &input) {
    const std::string key = squash(text);
    if (key.empty()) return false;
    const auto it = names().find(key);
    if (it == names().end()) {
        // "key 123": a key by its SDL scancode number, which is how keys.ini holds a key that has no name
        if (key.size() > 3 && key.size() <= 6 && key.compare(0, 3, "key") == 0 && std::all_of(key.begin() + 3, key.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
            const int number = std::atoi(key.c_str() + 3);
            if (number > 0 && number < kScancodes) {
                input = number;
                return true;
            }
        }
        return false;
    }
    input = it->second;
    return true;
}

}  // namespace

const char *action_name(int action) { return kActionNames[action]; }

const char *look_name(int look) {
    static const char *const names[kLookCount] = {"Crisp", "Crisp + smooth edges", "Soft", "Soft + smooth edges", "Sharp", "Sharp + smooth edges"};
    return names[look < 0 || look >= kLookCount ? 0 : look];
}

const char *look_word(int look) {
    static const char *const words[kLookCount] = {"crisp", "crisp_edges", "soft", "soft_edges", "sharp", "sharp_edges"};
    return words[look < 0 || look >= kLookCount ? 0 : look];
}

namespace {
// The last matching assignment wins. Preserve the surrounding file and its line endings.
template<class Match>
std::string with_line(const std::string &file, Match matches, const std::string &line) {
    std::size_t start = std::string::npos, length = 0;
    for (std::size_t pos = 0; pos < file.size();) {
        auto end = file.find('\n', pos);
        if (end == std::string::npos) end = file.size();
        const auto row = std::string_view(file).substr(pos, end - pos);
        const auto text = trim(row.substr(0, row.find(" #")));
        const auto eq = text.find('=');
        if (eq != std::string::npos && text.front() != '#' && text.front() != ';' && text.front() != '[' &&
            matches(text.substr(0, eq))) {
            // Replace just the assignment, not indentation, inline comments or CRLF.
            start = pos + row.find(text);
            length = text.size();
        }
        pos = end + 1;
    }
    auto result = file;
    if (start != std::string::npos) result.replace(start, length, line);
    else {
        if (!result.empty() && result.back() != '\n') result += '\n';
        result += line + '\n';
    }
    return result;
}

std::string with_setting(const std::string &file, std::string_view key, const std::string &line) {
    return with_line(file, [key](const auto &name) { return squash(name) == key; }, line);
}

}  // namespace

std::string with_look(const std::string &file_text, int look) {
    return with_setting(file_text, "look", std::string("look = ") + look_word(look));
}

std::string input_name(int input) {
    switch (input) {
    case kMouseLeft: return "Left Mouse";
    case kMouseRight: return "Right Mouse";
    case kMouseMiddle: return "Middle Mouse";
    case kMouseX1: return "Mouse X1";
    case kMouseX2: return "Mouse X2";
    case kWheelUp: return "Wheel Up";
    case kWheelDown: return "Wheel Down";
    case SDL_SCANCODE_RETURN: return "Enter";
    case SDL_SCANCODE_ESCAPE: return "Esc";
    case SDL_SCANCODE_KP_ENTER: return "Keypad Enter";
    default: break;
    }
    if (input > 0 && input < kScancodes) {
        const char *name = SDL_GetScancodeName(static_cast<SDL_Scancode>(input));
        if (name && *name) return name;
    }
    return "key " + std::to_string(input);
}

namespace {

std::string list(const Config &c, int action) {
    std::string out;
    for (int input : c.inputs[action]) out += (out.empty() ? "" : ", ") + input_name(input);
    return out.empty() ? "none" : out;
}

}  // namespace

std::string keys_text(const Config &config, int action) { return list(config, action); }

namespace {

// the way a key is written in keys.ini: its name when reading that name gives the key back, else "key <scancode number>"
std::string file_name(int input) {
    const std::string name = input_name(input);
    int back = 0;
    if (lookup(name, back) && back == input) return name;
    return "key " + std::to_string(input);
}

std::string action_line(int action, const std::string &keys) {
    const std::string name = kActionNames[action];
    return name + std::string(12 - std::min<std::size_t>(11, name.size()), ' ') + "= " + keys;
}

std::string default_layout(const Config &config, const char *title, const char *reserved,
                           const std::string &options = {}) {
    std::string text = std::string("# ") + title + " keyboard and mouse controls.\n"
        "# Edit a binding, save, then return focus to the game. Delete this file to restore defaults on restart.\n"
        "# Use comma-separated SDL key names or 'none'. Names refer to physical key positions.\n"
        "# Mouse inputs include Left Mouse, Right Mouse, Middle Mouse, Mouse X1, Mouse X2, Wheel Up and Wheel Down.\n"
        "# " + reserved + " are reserved. Invalid entries are logged.\n\n";
    for (int action = 0; action < ActionCount; ++action) {
        if (const char *comment = action_comment(action))
            text += std::string(action ? "\n" : "") + "# " + comment + "\n";
        text += action_line(action, list(config, action)) + "\n";
    }
    text += options;
    text += "\n# F2 cycles crisp, soft and sharp, with or without smooth edges.\n"
            "look = " + std::string(look_word(kDefaultLook)) + "\n";
    return text;
}

std::string common_card_lines(const Config &c, const char *shortcuts) {
    std::string text = "Start (pause, press start):  " + list(c, Start) + "\nSelect:  " + list(c, Select) +
        "\nD-pad (menus):  " + list(c, DpadUp) + ", " + list(c, DpadDown) + ", " + list(c, DpadLeft) + ", " + list(c, DpadRight) +
        "\nL3, R3 (sticks pressed in):  " + list(c, L3) + ", " + list(c, R3) + "\n";
    text += shortcuts;
    text += "F2 picture look, now: " + std::string(look_name(c.look < 0 ? kDefaultLook : c.look)) +
            " (sharp + smooth edges, sharp, crisp, crisp + smooth edges, soft, soft + smooth edges)\n"
            "On some laptops the F keys need the Fn key held down.\n";
    if (!c.inputs[Help].empty()) text += "This card at once: " + list(c, Help) + "\n";
    return text;
}

}  // namespace

std::string edited_file_text(std::string text, const Config &effective, const std::vector<int> &changed) {
    for (int action : changed) text = with_inputs(text, action, effective.inputs[action]);
    return text;
}

std::string with_inputs(const std::string &file_text, int action, const std::vector<int> &inputs) {
    std::string keys;
    for (int input : inputs) keys += (keys.empty() ? "" : ", ") + file_name(input);
    if (keys.empty()) keys = "none";
    return with_line(file_text, [action](const auto &key) { return action_number(key) == action; },
                     action_line(action, keys));
}

namespace {

// Return the explicitly assigned actions, including "none". An invalid
// assignment never suppresses a default or an earlier valid assignment.
template<class Extra>
std::array<bool, ActionCount> parse_bindings(const std::string &text, Config &config,
                                             std::vector<std::string> &problems, Extra extra) {
    std::array<bool, ActionCount> assigned{};
    int number = 0;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = trim(text.substr(pos, end - pos));
        pos = end + 1;
        ++number;
        const auto bad = [&](const std::string &why) { problems.push_back("line " + std::to_string(number) + " (" + line + "): " + why); };
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        // a comment after the value: " # ..."
        if (const std::size_t hash = line.find(" #"); hash != std::string::npos) line = trim(line.substr(0, hash));
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            bad("not 'name = keys', ignored");
            continue;
        }
        const auto key = line.substr(0, eq);
        const auto name = squash(key);
        const std::string value = trim(line.substr(eq + 1));
        if (name == "look") {
            const std::string v = squash(value);
            int found = -1;
            for (int i = 0; i < kLookCount; ++i)
                if (v == squash(look_word(i)) || v == std::to_string(i)) found = i;
            if (found < 0) bad("look is sharp edges, sharp, crisp, crisp edges, soft or soft edges, ignored");
            else config.look = found;
            continue;
        }

        // Old generated files contained this host shortcut. Keep their other
        // settings and comments intact, but never claim its keys.
        if (name == "menu" || extra(name, value, bad)) continue;
        const int action = action_number(key);
        if (action < 0) {
            bad("unknown name '" + trim(key) + "', ignored");
            continue;
        }
        std::vector<int> inputs;
        const bool none = squash(value) == "none" || value.empty();
        std::size_t from = 0;
        while (!none && from <= value.size()) {
            std::size_t comma = value.find(',', from);
            if (comma == std::string::npos) comma = value.size();
            std::string token = trim(value.substr(from, comma - from));
            from = comma + 1;
            if (token.empty()) continue;  // the comma key itself is written "Comma"
            int input = 0;
            if (!lookup(token, input)) {
                bad("'" + token + "' is not a key or mouse button, that one is ignored");
            } else if (is_reserved(input)) {
                bad("'" + token + "' is reserved by the game and cannot be rebound");
            } else if (std::find(inputs.begin(), inputs.end(), input) == inputs.end()) {
                inputs.push_back(input);
            }
        }
        if (inputs.empty() && !none) {
            problems.push_back("line " + std::to_string(number) + ": nothing usable for " + kActionNames[action] + ", the default stays");
            continue;
        }
        config.inputs[action] = std::move(inputs);
        assigned[action] = true;
    }
    return assigned;
}

}  // namespace
}  // namespace keymap
