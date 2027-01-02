#pragma once

#include "ps2/disc_access.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ps2::disc {

struct Entry {
    std::uint32_t sector;
    std::uint32_t size;
    bool directory;
};

using Reader = std::function<std::size_t(std::uint64_t offset, void *out, std::size_t size)>;
using Probe = std::function<bool(std::uint64_t offset, std::size_t size)>;

bool open(const std::string &name, std::uint64_t size, Reader reader, Probe probe = {});
// Admit immutable optical bytes whose retained reader can also run on the
// host staging worker. The optional readiness probe remains owner-only.
bool open_retained(const std::string &name, std::uint64_t size, Reader reader, Probe probe = {});
NativeRead prepare_sector_read(std::uint32_t sector, std::uint32_t count);
bool native_read_current(std::uint64_t mount);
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

// Read SYSTEM.CNF's BOOT2 file from the open ISO without extracting it. Returns its guest path and exact ELF bytes.
// Host allocation limits: 64 KiB for SYSTEM.CNF and 128 MiB for the ELF (including non-loadable/debug data).
// On failure outputs are cleared and why explains the problem.
bool read_boot_elf(std::string &program, std::vector<std::uint8_t> &elf, std::string &why);

// Bound IOMAN source. FileCursor owns offsets, EOF and guest publication.
struct OpticalFile {
    std::uint32_t sector = 0;

    bool bind(const std::string &path, std::uint32_t &size) {
        const auto entry = disc::find(path);
        if (!entry || entry->directory) return false;
        sector = entry->sector;
        size = entry->size;
        return true;
    }

    void read(std::uint64_t offset, void *out, std::size_t n) const {
        disc::read_bytes(std::uint64_t{sector} * disc::kSector + offset, out, n);
    }
};

} // namespace ps2::disc
