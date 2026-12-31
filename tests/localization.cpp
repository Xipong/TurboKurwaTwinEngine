#include "ps2/localization.hpp"
#include <cassert>

int main() {
    using namespace ps2::localization;
    constexpr std::string_view input = "\xef\xbb\xbf LANG1\r\n# test\n"
        "name = {last}, {first} {{ok}}\r\nno = none\nno = later\nno = again\n"
        "broken = \xc0\xaf\nunsupported = ?\nunknown = ignore\nempty = \nhello = Привет";
    const auto schema = [](std::string_view key) -> std::optional<Fields> {
        static constexpr std::string_view names[]{"first", "last"};
        if (key == "unknown") return std::nullopt;
        return key == "name" ? Fields(names) : Fields{};
    };
    const auto supported = [](std::string_view text) { return text.find('?') == text.npos; };
    assert(!Catalog::parse(input, "LANG1", input.size()-1, schema, supported));
    assert(!Catalog::parse(input, "LANG2", input.size(), schema, supported));
    const auto catalog = Catalog::parse(input, "LANG1", input.size(), schema, supported);
    assert(catalog && !catalog->empty());
    for (auto key : {"no", "broken", "unsupported", "unknown", "empty", "absent"})
        assert(!catalog->format(key, {}, 30));
    assert(catalog->format("hello", {}, 6) == U"Привет");
    assert(!catalog->format("hello", {}, 5));
    constexpr std::u32string_view args[]{U"{last}", U"李"};
    assert(catalog->format("name", args, 14) == U"李, {last} {ok}");
    assert(!catalog->format("name", {}, 14));
    constexpr std::string_view field[]{"n"};
    for (auto bad : {"{n}{n}", "{x}", "{}", "{n", "{{n}}", "{n}\n"})
        assert(!ps2::named_text::compile(bad, field));
    std::u32string retained = U"retained";
    assert(ps2::utf8::decode("\xed\xa0\x80", 1, retained) == ps2::utf8::Error::encoding);
    assert(ps2::utf8::decode("ab", 1, retained) == ps2::utf8::Error::capacity);
    assert(retained == U"retained" && ps2::utf8::sanitize("\xe2(\xa1") == "?(?");
}
