#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace host_profile {
// Read the executable's address range before sampling. Symbol lookup may
// allocate and access the filesystem, so build the table after joining.
struct Image {
    std::uintptr_t begin, end;
    Image();
    bool contains(std::uintptr_t pc) const { return begin <= pc && pc < end; }
};

class Symbols {
    struct Symbol {
        std::uint32_t rva;
        std::string name;
    };
    std::vector<Symbol> symbols;
    std::unordered_map<std::uintptr_t, std::string> cache;
public:
    const Image image;
    Symbols();
    std::string describe(std::uintptr_t address);
};
} // namespace host_profile
