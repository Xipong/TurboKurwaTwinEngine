#pragma once
// SDL-owned controls and notices. Only the public hooks in controls.hpp are
// visible to the presentation and watchdog threads.
#include "window/controls.hpp"
#include "window/platform.hpp"
#include "desktop_input.hpp"
#include "keymap.hpp"
#include "ps2/system.hpp"
#include <functional>
#include <string>

namespace host_window {

extern bool g_pad_log;
extern SDL_GameController *g_pads[2];
extern desktop_input::State g_desktop;
extern keymap::Config g_keys;
extern std::string g_keys_path;
extern int g_look;
extern bool g_look_forced;
extern std::string g_speed_title, g_game_title, g_notice_text, kStartNotice, g_note_text;
extern Uint32 g_notice_until, g_focus_gained_ticks, g_note_until;

void open_available_pads();
void load_pad_script(const std::string &path);
void initialize_bindings();
void load_keys(bool create_if_missing=true);
void reload_keys_if_changed();
void publish_key_bindings();
bool rewrite_keys_file(const std::function<std::string(const std::string &)> &change, const char *what);
void cycle_look();
#ifdef _WIN32
void edit_keys_file();
#endif

void refresh_title();
void refresh_cursor();
void request_quick(ps2::QuickKey key);
void toggle_fullscreen();
bool handle_hotkey(SDL_Scancode key);
bool is_help_key(SDL_Scancode key);
void show_key_card(const char *why);
void take_key_card_answer();
void show_notice();
void paint_notice();
bool admit_card_shutdown();
void close_window();

} // namespace host_window
