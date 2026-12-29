#pragma once

#include <optional>
#include <string_view>

namespace ps2::disc::config {

constexpr std::string_view trim(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    return begin == std::string_view::npos ? std::string_view{} : text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

constexpr bool matches(std::string_view text, std::string_view upper) {
    if (text.size() != upper.size()) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (c != upper[i]) return false;
    }
    return true;
}

// The boot loader and ROMVER must use the same assignment, including
// unqualified boot names, byte-order marks and sector padding.
constexpr std::optional<std::string_view> boot2(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    text = text.substr(0, text.find('\0'));
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        const auto equal = line.find('=');
        if (equal != std::string_view::npos && matches(trim(line.substr(0, equal)), "BOOT2"))
            return trim(line.substr(equal + 1));
    }
    return {};
}

constexpr bool disc_program(std::string_view path) {
    const auto colon = path.find(':');
    return !path.empty() && (colon == std::string_view::npos || matches(path.substr(0, colon), "CDROM0"));
}

// A serial prefix describes the disc territory, independently of the
// physical layout. Use the configured console territory for unknown names.
constexpr char region(std::string_view text, char console) {
    const auto program = boot2(text);
    if (!program || !disc_program(*program)) return console;
    auto name = *program;
    const auto last = name.find_last_of(":/\\");
    if (last != std::string_view::npos) name.remove_prefix(last + 1);
    const auto id = trim(name).substr(0, 4);
    constexpr struct { std::string_view prefix; char region; } regions[] = {
        {"SCUS", 'A'}, {"SLUS", 'A'}, {"PBPX", 'A'}, {"SLES", 'E'}, {"SCES", 'E'}, {"SLED", 'E'}, {"SCED", 'E'}, {"PCPX", 'E'},
        {"SLPS", 'J'}, {"SCPS", 'J'}, {"SLPM", 'J'}, {"SCPM", 'J'}, {"PAPX", 'J'}, {"SLKA", 'K'}, {"SCKA", 'K'}, {"SLAJ", 'H'}, {"SCAJ", 'H'},
    };
    for (const auto &entry : regions) if (matches(id, entry.prefix)) return entry.region;
    return console;
}

} // namespace ps2::disc::config
