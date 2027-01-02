#pragma once

#ifdef _WIN32
#include "window/platform.hpp"
#include <SDL_syswm.h>
#include <string>

namespace host_window {

// A synchronous Win32 picker on the SDL owner. Child menus are borrowed:
// the root destroys the entire tree, including on an early return.
class PopupMenu {
public:
    explicit PopupMenu(SDL_Window *window) {
        SDL_SysWMinfo info{};
        SDL_VERSION(&info.version);
        if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WINDOWS) return;
        owner_ = info.info.win.window;
        root_ = CreatePopupMenu();
    }
    ~PopupMenu() { if (root_) DestroyMenu(root_); }
    PopupMenu(const PopupMenu &) = delete;
    PopupMenu &operator=(const PopupMenu &) = delete;

    HMENU root() const { return root_; }
    HMENU submenu(const std::wstring &name) const {
        if (!root_) return nullptr;
        const auto child = CreatePopupMenu();
        if (child && !AppendMenuW(root_, MF_POPUP, reinterpret_cast<UINT_PTR>(child), name.c_str())) {
            DestroyMenu(child);
            return nullptr;
        }
        return child;
    }
    void separator() const { AppendMenuW(root_, MF_SEPARATOR, 0, nullptr); }
    static void item(HMENU group, UINT_PTR id, const std::wstring &label, bool checked = false, bool enabled = true) {
        if (group) AppendMenuW(group, MF_STRING | (checked ? MF_CHECKED : 0) | (id && enabled ? 0 : MF_GRAYED),
                               id, label.c_str());
    }
    // Zero denotes cancellation, not a selectable command.
    int choose() const {
        if (!root_) return 0;
        RECT rect{};
        GetClientRect(owner_, &rect);
        POINT center{rect.right / 2, rect.bottom / 2};
        ClientToScreen(owner_, &center);
        const int cursor = SDL_ShowCursor(SDL_QUERY);
        SDL_ShowCursor(SDL_ENABLE);
        const int id = TrackPopupMenu(root_, TPM_RETURNCMD | TPM_NONOTIFY | TPM_CENTERALIGN | TPM_VCENTERALIGN,
                                      center.x, center.y, 0, owner_, nullptr);
        SDL_ShowCursor(cursor);
        return id;
    }
private:
    HWND owner_{};
    HMENU root_{};
};

} // namespace host_window
#endif
