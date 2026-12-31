#include "ps2/program_banks.hpp"
#include <utility>
#include <string_view>

namespace {
using Bytes = std::vector<std::uint8_t>;
constexpr std::string_view paths[]{"memory", "a", "b"};
const Bytes memory{'T','E','S','T','B','A','N','K', 10,0,0,0, 3,0,0,0,
    1,0,0,0, 1,0,0,0, 2,0,0,0,
    2,0,0,0, 3,0,0,0, 1,0,0,0,
    1,0,0,0, 7,0,0,0, 2,0,0,0, '0','4','5','6','9'};
const Bytes flat{'T','E','S','T','B','A','N','K', 1,0,0,0, 0,0,0,0, 'z'};

void check(bool ok) {
    if (!ok) throw std::logic_error("unexpected bank result");
}

Bytes load(const Bytes& data, std::size_t size, std::size_t header, Bytes a = {'1','2','7','8'}) {
    bool accepted = false;
    auto read = [&](std::string_view name, std::size_t bound) -> Bytes {
        if (name == "memory") {
            check(bound == (64u << 20) + 16);
            return data;
        }
        check(accepted && header != 0);
        if (name == "a") {
            check(bound == 4);
            return a;
        }
        check(name == "b" && bound == 1);
        return {'3'};
    };
    return ps2::ee::restore_banks(read, paths, "TESTBANK", size, [&](std::span<const std::uint8_t> bytes) {
        accepted = bytes.size() == header;
        return accepted;
    });
}

void reject(const Bytes& data, std::size_t size = 10, std::size_t header = 52, Bytes a = {}) {
    try { load(data, size, header, a); }
    catch (const std::runtime_error&) { return; }
    check(false);
}
} // namespace

int main() {
    check(load(memory, 10, 52) == Bytes({'0','1','2','3','4','5','6','7','8','9'}));
    check(load(flat, 0, 16) == Bytes{'z'});
    reject(memory, 10, 0); // policy must run before bank reads
    reject(memory, 11);
    reject(flat, 1, 16); // fixed partition cannot be replaced by a flat file
    reject(memory, 10, 52, Bytes(3));
    reject(memory, 10, 52, Bytes(5));
    for (auto [index, value] : {std::pair{0, 0}, {8, 0}, {11, 5}, {15, 255},
                                {16, 0}, {16, 3}, {24, 0}, {32, 2}, {44, 9}, {51, 255}}) {
        auto bad = memory;
        bad[index] = value;
        reject(bad, 0, 52, Bytes(4));
    }
    auto short_file = memory;
    short_file.pop_back();
    reject(short_file, 10, 52, Bytes(4));
}
