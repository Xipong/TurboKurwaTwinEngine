#pragma once

#include "input/key_layout.hpp"
#include <initializer_list>

namespace keymap {

// Track changed rows in first-edit order. A failed write retains all rows
// (including both sides of a swap), not a stale copy of their values.
class BindingEdits {
public:
    void add(int action) {
        if (std::find(rows_.begin(), rows_.end(), action) == rows_.end()) rows_.push_back(action);
    }
    void clear() { rows_.clear(); }
    const std::vector<int> &rows() const { return rows_; }

    bool commit(const std::vector<int> &actions, auto write) {
        for (int action : actions) add(action);
        if (!write(rows())) return false;
        clear();
        return true;
    }

    // An implicit fallback may have been suppressed by a conflicting
    // binding, with no row in the file. Persist its empty value when a
    // changed row frees that key, or reload would resurrect the fallback.
    void compare(const auto &before, const auto &next, int fallback, int key) {
        const auto contains = [key](const auto &keys) {
            return std::find(keys.begin(), keys.end(), key) != keys.end();
        };
        for (int i = 0; i < int(std::size(next.inputs)); ++i) {
            if (before.inputs[i] == next.inputs[i]) continue;
            add(i);
            if (i != fallback && next.inputs[fallback].empty() &&
                contains(before.inputs[i]) && !contains(next.inputs[i])) add(fallback);
        }
    }
private:
    std::vector<int> rows_;
};

// Only unassigned defaults yield to explicit bindings. Read the entire
// profile before deciding, so row order is immaterial.
inline void suppress_conflicts(auto &profile, int fallback) {
    auto &keys = profile.inputs[fallback];
    std::erase_if(keys, [&](int input) { return profile.uses(input, fallback); });
}

// Restore a route for an unreachable action without stealing bindings or
// dropping its existing inputs. The host chooses which events can reach it.
inline int recover_binding(auto &profile, int action, auto blocked, auto reserved,
                           std::initializer_list<int> preferred, int first, int end, auto named) {
    auto &keys = profile.inputs[action];
    if (!std::all_of(keys.begin(), keys.end(), blocked)) return 0;
    const auto available = [&](int key) { return !reserved(key) && !profile.uses(key); };
    for (int key : preferred) {
        if (available(key)) { keys.insert(keys.begin(), key); return key; }
    }
    for (int key = first; key < end; ++key) {
        if (available(key) && named(key)) { keys.insert(keys.begin(), key); return key; }
    }
    return 0;
}

} // namespace keymap
