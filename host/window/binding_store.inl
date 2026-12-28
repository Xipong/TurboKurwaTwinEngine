// Session state for the host's layout. The adapter supplies the default
// layout, status text, post-parse policy and cursor update.
#include "ps2/system.hpp"
#include "ps2/os.hpp"
#include "ps2/video.hpp"
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace host_window {

keymap::Config g_keys = binding_profile::defaults();
std::string g_keys_path;
keymap_file::Snapshot g_keys_disk;
bool g_keys_disk_known=false,g_keys_reload_needed=false;
std::filesystem::file_time_type g_keys_time{};
// The picture look (F2): how the picture is enlarged and smoothed for the window (display only, the game and the saved pictures do not
// change). The choice sits in keys.ini ('look = ...'); PS2_LOOK=0..5 or a look word overrides it for a run and is not written.
int g_look = keymap::kDefaultLook;
bool g_look_forced = false;

void remember_keys_time() {
    std::error_code error;
    const auto t = std::filesystem::last_write_time(ps2::os::path(g_keys_path), error);
    if (!error) g_keys_time = t;
}

// Reads keys.ini completely; atomically creates defaults only when absent.
// I/O failure preserves current bindings. Invalid parsed lines are still logged.
static void load_bindings(bool create_if_missing) {
    bool have = false;
    try {
        const auto path=std::filesystem::absolute(ps2::os::path(g_keys_path));
        auto snapshot=keymap_file::read(path);
        have=snapshot.exists;
        if (!have) {
            if (!create_if_missing) return;
            const auto defaults=binding_profile::default_file_text();
            keymap_file::commit(path,snapshot,defaults);
            snapshot={true,defaults};
            std::fprintf(stderr,"[keys] created %s with the default keys\n",g_keys_path.c_str());
        }
        g_keys_disk=std::move(snapshot);g_keys_disk_known=true;g_keys_reload_needed=false;
    } catch(const std::exception &error) {
        // In particular, focus return must not replace working bindings after
        // a partial/failed read or overwrite an unreadable file with defaults.
        publish_key_bindings();
        std::fprintf(stderr,"[keys] cannot load/create %s: %s; current bindings kept\n",g_keys_path.c_str(),error.what());
        return;
    }
    keymap::Config config = binding_profile::defaults();
    std::vector<std::string> problems;
    if (have) keymap::parse(g_keys_disk.bytes, config, problems);
    prepare_bindings(config, have && problems.empty());
    for (const std::string &p : problems) std::fprintf(stderr, "[keys] %s, %s\n", g_keys_path.c_str(), p.c_str());
    g_keys = config;
    publish_key_bindings();
    if (!g_look_forced && config.look >= 0) g_look = config.look;
    g_keys.look = g_look;
    ps2::set_video_options(static_cast<std::uint32_t>(g_look));
    remember_keys_time();
    std::fprintf(stderr, "[keys] %s: %s%zu problem%s\n", g_keys_path.c_str(), have ? "read, " : "defaults, ", problems.size(),
                 problems.size() == 1 ? "" : "s");
    refresh_binding_cursor();
}

// when the window gets the focus back, and when the key card opens: pick up changes the player made to keys.ini
void reload_keys_if_changed() {
    if (g_keys_path.empty()) return;
    std::error_code error;
    const auto t = std::filesystem::last_write_time(ps2::os::path(g_keys_path), error);
    if (error || t != g_keys_time || g_keys_reload_needed) load_keys();  // missing: written again with the defaults
}

#ifdef _WIN32
void edit_keys_file() {
    const std::wstring path = ps2::os::path(g_keys_path).wstring();
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}
#endif
// keys.ini with some lines changed (`change` maps the file's text to the new text, e.g. with keymap::with_look), the other lines as they are
bool rewrite_keys_file(const std::function<std::string(const std::string &)> &change, const char *what) {
    if (g_keys_path.empty()) return false;
    const auto report = [&](const std::exception &error) {
        std::fprintf(stderr, "[keys] cannot save %s (%s): %s; changes are session-only\n",
                     g_keys_path.c_str(), what, error.what());
    };
    try {
        keymap_file::require(g_keys_disk_known,"reload keys.ini before saving");
        const auto path=std::filesystem::absolute(ps2::os::path(g_keys_path));
        const auto bytes=change(g_keys_disk.exists?g_keys_disk.bytes:binding_profile::default_file_text());
        keymap_file::commit(path,g_keys_disk,bytes);
        g_keys_disk={true,bytes};
        remember_keys_time();
        return true;
    } catch (const keymap_file::ExternalEdit &error) {
        g_keys_reload_needed = true;
        report(error);
    } catch (const std::exception &error) {
        report(error);
    }
    return false;
}

// F2 also saves the new look without replacing unrelated bindings.
void cycle_look() {
    g_look = (g_look + 1) % keymap::kLookCount;
    g_keys.look = g_look;
    ps2::set_video_options(static_cast<std::uint32_t>(g_look));
    g_notice_text = std::string("Picture look (F2): ") + keymap::look_name(g_look);
    g_notice_until = SDL_GetTicks() + 4000;
    refresh_title();
    std::fprintf(stderr, "[video] picture look %d: %s\n", g_look, keymap::look_name(g_look));
    if (g_look_forced) return;
    rewrite_keys_file([](const std::string &t) { return keymap::with_look(t, g_look); }, "look");
}

}  // namespace host_window
