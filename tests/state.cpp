#include "ps2/state_stream.hpp"
#include <algorithm>

using namespace ps2::state;

static int memory_roundtrip() {
    constexpr unsigned page = 4096;
    std::vector<std::uint8_t> program(page + 19, 0x56), data(5 * page, 0);
    std::copy(program.begin(), program.end(), data.begin() + page);
    data[4 * page - 1] = 9;
    Writer plain;
    plain.memory(data);
    if (plain.out != data) return 5;
    Writer saved;
    saved.use_memory_pages();
    saved.memory(data, {page, program});
    if (saved.out.size() < page || saved.out.size() >= page + 64) return 6;
    const auto original = data;
    auto decode = [&](std::size_t n) {
        Reader input(saved.out.data(), n);
        input.use_memory_pages();
        auto prefix = input;
        prefix.skip_memory(data.size(), {page, program});
        prefix.require_end();
        input.memory(data, {page, program});
        input.require_end();
    };
    std::fill(data.begin(), data.end(), 0xab);
    try { decode(saved.out.size() - 1); return 7; } catch (const std::runtime_error &) {}
    if (data.front() != 0xab) return 8;
    decode(saved.out.size());
    if (data != original) return 9;
    // A changed program byte (even zero) overrides the seed. No previous
    // snapshot or stale post-checkpoint bytes may be required to restore it.
    data[page] = 0;
    saved.out.clear();
    saved.memory(data, {page, program});
    data[page] = 7;
    decode(saved.out.size());
    if (data[page] || data.back() || data[4 * page - 1] != 9) return 10;
    try {
        Reader wrong(saved.out.data(), saved.out.size());
        wrong.use_memory_pages();
        wrong.memory(data);
        return 11;
    } catch (const std::runtime_error &) {}
    saved.out[16] ^= 0x80; // nonexistent page, not another literal
    try { decode(saved.out.size()); return 12; } catch (const std::runtime_error &) {}
    return 0;
}

// A contiguous literal run crosses both mixed mask bytes and full mask bytes.
// Compare the production Writer against the original page-by-page wire format.
static int contiguous_literals() {
    constexpr unsigned page = 4096, pages = 41;
    std::vector<std::uint8_t> seed(25 * page + 13, 0x37), data(pages * page);
    const MemorySeed init{3 * page, seed};
    std::copy(seed.begin(), seed.end(), data.begin() + init.at);
    std::vector<std::uint8_t> mask{0xc0, 0xff, 0xff, 0x1f, 0, 1};
    for (unsigned i = 0; i < pages; ++i)
        if (mask[i / 8] & (1u << (i % 8))) data[(i + 1) * page - 1] ^= 0xa5;
    Writer reference;
    auto extent = static_cast<std::uint32_t>(data.size()), offset = init.at;
    auto length = static_cast<std::uint32_t>(seed.size()), crc = ps2::crc32(mask);
    reference.fields(extent, offset, length, crc);
    reference.bytes(mask.data(), mask.size());
    for (unsigned i = 0; i < pages; ++i)
        if (mask[i / 8] & (1u << (i % 8))) reference.bytes(data.data() + i * page, page);

    struct CountingWriter : Writer {
        unsigned literals{};
        void bytes(void *p, std::size_t n) override {
            if (n >= page) ++literals;
            Writer::bytes(p, n);
        }
    } saved;
    saved.use_memory_pages();
    saved.memory(data, init);
    if (saved.out != reference.out || saved.literals != 2) return 13;
    std::vector<std::uint8_t> live(data.size(), 0xeb);
    Reader reader(saved.out.data(), saved.out.size());
    reader.use_memory_pages();
    reader.memory(live, init);
    reader.require_end();
    return live == data ? 0 : 14;
}

int main() {
    if (int result = contiguous_literals()) return result;
    if (int result = memory_roundtrip()) return result;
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
