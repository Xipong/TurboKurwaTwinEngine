#include "ps2/state_stream.hpp"

using namespace ps2::state;

int main() {
    std::map<int, std::string> records{{3, "left"}, {5, "right"}};
    Writer writer;
    writer.tag("device");
    bool active = true;
    writer.pod(active);
    writer.map(records, [&](std::string &s) { writer.str(s); });

    auto decode = [&](std::size_t n, auto &live) {
        Reader reader(writer.out.data(), n);
        reader.tag("device");
        bool restored = false;
        reader.pod(restored);
        reader.map(live, [&](std::string &s) { reader.str(s); });
        reader.require_end();
        return restored;
    };
    const std::map<int, std::string> original{{1, "keep"}};
    auto live = original;
    // A partial record must not publish a half-restored device table.
    for (std::size_t n = 0; n < writer.out.size(); ++n) {
        try {
            decode(n, live);
            return 1;
        } catch (const std::runtime_error &) {
            if (live != original) return 2;
        }
    }
    if (!decode(writer.out.size(), live) || live != records) return 3;
    writer.out[8] = 2; // The boolean follows the eight-byte section tag.
    try {
        decode(writer.out.size(), live);
        return 4;
    } catch (const std::runtime_error &) {
        return 0;
    }
}
