#pragma once

#include "ps2/disc_access.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ps2::disc {

// True when the optical address space comes from the installed volumes.
bool is_native_data();

struct Entry {
    std::uint32_t sector;
    std::uint32_t size;
    bool directory;
};

using Reader = std::function<std::size_t(std::uint64_t offset, void *out, std::size_t size)>;
using Probe = std::function<bool(std::uint64_t offset, std::size_t size)>;

bool open(const std::string &name, std::uint64_t size, Reader reader, Probe probe = {});
// Resolve SYSTEM.CNF without loading a second ELF buffer.
bool read_boot_program(std::string &program, std::string &why);
bool read(std::uint32_t sector, std::uint32_t count, void *out);
// Raw optical transfers preserve the drive's short-read zero fill. Boot
// and module files use the exact-length reader instead.
void read_bytes(std::uint64_t offset, void *out, std::size_t size);
bool ready(std::uint32_t sector, std::uint32_t count);
std::optional<Entry> find(const std::string &path);  // layer 0's file system first, as cdvdman's sceCdSearchFile
std::optional<Entry> find(const std::string &path, int layer);  // sceCdLayerSearchFile: layer 1's entry when it has one
std::uint32_t layer1_start();
std::uint64_t sector_count();

// Read SYSTEM.CNF's BOOT2 file from the open ISO without extracting it. Returns its guest path and exact ELF bytes.
// Host allocation limits: 64 KiB for SYSTEM.CNF and 128 MiB for the ELF (including non-loadable/debug data).
// On failure outputs are cleared and why explains the problem.
bool read_boot_elf(std::string &program, std::vector<std::uint8_t> &elf, std::string &why);

}
