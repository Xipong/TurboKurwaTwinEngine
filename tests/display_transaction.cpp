#include "window/display_transaction.hpp"
#include <cassert>
#include <stdexcept>

int main() {
    using namespace host_window;
    const WindowMode actual{640, 360, false};
    const WindowChange next{{1280, 720, true}, true, 2};
    auto client = actual;
    unsigned changes = 0, commits = 0;
    bool reject_window = false, reject_restore = false;
    std::string error;
    auto set = [&](WindowChange change, std::string &why) {
        ++changes;
        assert(change.update_restore);
        if (change.target == next.target) {
            assert(change.center_display == 2);
            client = change.target; // SDL can partially apply even on failure
            if (reject_window) { why = "window rejected"; return false; }
        } else {
            assert(change.target == actual && change.center_display == -1);
            if (reject_restore) { why = "cannot resize"; return false; }
            client = actual;
        }
        return true;
    };
    auto finish = [&](std::string &why) {
        ++commits;
        assert(client == next.target);
        why = "drawable rejected";
        return false;
    };
    assert(display_transaction(actual, next, set, finish, error) == DisplayResult::restored);
    assert(changes == 2 && commits == 1 && client == actual && error == "drawable rejected");
    reject_window = true;
    assert(display_transaction(actual, next, set, finish, error) == DisplayResult::restored);
    assert(changes == 4 && commits == 1 && client == actual && error == "window rejected");
    reject_window = false;
    reject_restore = true;
    auto save = [](std::string &) -> bool { throw std::runtime_error("save failed"); };
    assert(display_transaction(actual, next, set, save, error) == DisplayResult::restore_failed);
    assert(changes == 6 && error == "save failed; restore failed: cannot resize");
    reject_restore = false;
    assert(display_transaction(actual, next, set, [](std::string &) { return true; }, error) == DisplayResult::committed);
    assert(changes == 7 && client == next.target && error.empty());

    // A fullscreen toggle alone must not replace the remembered client size.
    const WindowChange toggle{{640, 360, true}, false};
    auto toggle_set = [&](WindowChange change, std::string &) {
        assert(!change.update_restore && change.center_display == -1);
        if (change.target == actual) throw std::runtime_error("restore unavailable");
        assert(change.target == toggle.target);
        return true;
    };
    assert(display_transaction(actual, toggle, toggle_set, save, error) == DisplayResult::restore_failed);
    assert(error == "save failed; restore failed: restore unavailable");
}
