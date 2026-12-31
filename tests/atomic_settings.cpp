#include "input/key_snapshot.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

int main() {
    const auto root = fs::absolute(fs::temp_directory_path()) /
        ("tkte-settings-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(root)) return 1;
    const auto keys = root / u8"профиль" / "keys.ini";
    const auto sibling = keys.parent_path() / "keys.ini.tmp";
    using namespace keymap_file;
    commit(keys, {}, "old", {.create_parents=true});
    const auto original = read(keys);
    assert(original.exists && original.bytes == "old");
    std::ofstream(sibling) << "other writer";

    // The conflict is introduced *after* observing a complete, closed staging
    // file. The second writer must have its own staging file and win intact.
    bool refused = false;
    try {
        ps2::os::replace_settings_file(keys, "stale", [&] {
            fs::path staging;
            for (const auto &entry : fs::directory_iterator(keys.parent_path())) {
                if (entry.path() != sibling && entry.path() != keys) staging = entry.path();
            }
            assert(!staging.empty() && read(staging).bytes == "stale");
            commit(keys, original, "external");
            assert(read(staging).bytes == "stale");
            if (read(keys) != original) throw ExternalEdit();
        });
    } catch (const ExternalEdit &) { refused = true; }
    assert(refused && read(keys).bytes == "external");
    refused = false;
    try { commit(keys, original, "old"); } catch (const ExternalEdit &) { refused = true; }
    assert(refused); // even an apparent no-op must compare the original snapshot
    commit(keys, read(keys), "new");
    assert(read(keys).bytes == "new" && read(sibling).bytes == "other writer");
    for (const auto &entry : fs::directory_iterator(keys.parent_path()))
        assert(entry.path() == sibling || entry.path() == keys);

    // Force the first move to fail, then reject the retry in the verifier.
    const auto blocked = root / "blocked.ini";
    int checks = 0;
    refused = false;
    try {
        ps2::os::replace_settings_file(blocked, "first", [&] {
            if (++checks > 1) throw ExternalEdit();
            assert(fs::create_directory(blocked));
        }, {.attempts=2});
    } catch (const ExternalEdit &) { refused = true; }
    assert(checks == 2 && refused && fs::is_directory(blocked));
    assert(fs::remove(blocked));
    for (const auto &entry : fs::directory_iterator(root)) assert(entry.path() == keys.parent_path());

    std::error_code error;
    fs::create_directory_symlink(keys.parent_path(), root / "linked", error);
    if (!error) {
        refused = false;
        try { commit(root / "linked" / "absent.ini", {}, "wrong"); }
        catch (const std::runtime_error &) { refused = true; }
        assert(refused && !fs::exists(keys.parent_path() / "absent.ini"));
    }
    fs::remove_all(root);
}
