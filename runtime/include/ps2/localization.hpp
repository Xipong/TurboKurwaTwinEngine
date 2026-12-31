#pragma once
#include "ps2/named_text.hpp"
#include <map>
#include <set>
#include <utility>

namespace ps2::localization {
using Fields = std::span<const std::string_view>;

// Editable UTF-8 overrides. Only keys in the supplied schema are eligible.
// A malformed translation (including an ambiguous key) falls back locally;
// an oversize file or wrong header rejects the entire catalog.
class Catalog {
public:
    template<class Schema, class Supports>
    static std::optional<Catalog> parse(std::string_view bytes, std::string_view header,
                                         std::size_t max_catalog_bytes, Schema schema, Supports supported) {
        if (bytes.size() > max_catalog_bytes) return std::nullopt;
        if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
        const auto first = take_line(bytes);
        if (trim(first) != header) return std::nullopt;

        Catalog catalog;
        std::set<std::string, std::less<>> seen;
        while (!bytes.empty()) {
            const auto line = trim(take_line(bytes));
            if (line.empty() || line.starts_with('#')) continue;
            const auto equal = line.find('=');
            if (equal == line.npos) continue;
            const auto key = trim(line.substr(0, equal));
            const auto fields = schema(key);
            if (!fields) continue;
            if (!seen.emplace(key).second) {
                // No definition of an ambiguous key is selected.
                const auto previous = catalog.entries_.find(key);
                if (previous != catalog.entries_.end()) catalog.entries_.erase(previous);
                continue;
            }
            const auto value = trim(line.substr(equal + 1));
            if (value.empty() || !supported(value)) continue;
            if (auto program = named_text::compile(value, *fields))
                catalog.entries_.emplace(key, std::move(*program));
        }
        return catalog;
    }

    bool empty() const { return entries_.empty(); }

    std::optional<std::u32string> format(std::string_view key,
                                         std::span<const std::u32string_view> values,
                                         std::size_t limit) const {
        const auto entry = entries_.find(key);
        if (entry == entries_.end()) return std::nullopt;
        return named_text::render(entry->second, values, limit);
    }

private:
    static std::string_view take_line(std::string_view &text) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
        return line;
    }

    static std::string_view trim(std::string_view text) {
        const auto first = text.find_first_not_of(" \t\r");
        return first == text.npos ? std::string_view{} :
            text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
    }

    std::map<std::string, named_text::Program, std::less<>> entries_;
};
}
