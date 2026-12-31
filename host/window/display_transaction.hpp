#pragma once
#include <exception>
#include <string>

namespace host_window {

struct WindowMode {
    int width{}, height{};
    bool fullscreen{};
    bool operator==(const WindowMode &) const = default;
};

struct WindowChange {
    WindowMode target;
    bool update_restore{};
    int center_display = -1;
};

enum class DisplayResult { committed, restored, restore_failed };

// A rejected change may already have resized the client or left fullscreen.
// The last step must leave its own state intact on failure. Only the window
// needs compensating here. Centering is a request, not part of restoration.
template<class Set, class Commit>
DisplayResult display_transaction(WindowMode before, WindowChange change, Set set,
                                  Commit commit, std::string &error) {
    error.clear();
    try {
        if (set(change, error) && commit(error)) return DisplayResult::committed;
    } catch (const std::exception &e) {
        error = e.what();
    }
    std::string rollback;
    try {
        if (set(WindowChange{before, change.update_restore}, rollback)) return DisplayResult::restored;
    } catch (const std::exception &e) {
        rollback = e.what();
    }
    error += "; restore failed: " + rollback;
    return DisplayResult::restore_failed;
}

} // namespace host_window
