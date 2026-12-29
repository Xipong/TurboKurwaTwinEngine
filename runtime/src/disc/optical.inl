#include "ps2/optical_disc.hpp"
#include "disc/volumes.hpp"
#include "disc/transfer.hpp"
#include "ps2/os.hpp"
#include <memory>
#include <stdexcept>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string_view>

namespace ps2::disc {

namespace {

bool g_native_data = false;
Reader g_reader;
Probe g_probe;
std::uint64_t g_size = 0;
std::uint32_t g_layer1 = 0;
std::map<std::string, Entry> g_index;
// Plain cdrom0 lookup prefers layer zero. Keep a second index for
// sceCdLayerSearchFile so matching names on layer one stay addressable.
std::map<std::string, Entry> g_index1;
bool g_walking_layer1 = false;
bool g_indexed = false;  // the reads while the file system is being read are not the game's

std::uint32_t u32(const std::uint8_t *p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

using detail::upper;

// The image is untrusted (a damaged rip, or a crafted file): a directory that cannot be right is left out with one line, never
// read past its buffer. No real directory is near this size (a record is at least 34 bytes: 16 MiB is half a million names).
constexpr std::uint32_t kMaxDirectory = 16u << 20;

void damaged(const std::string &prefix, std::uint32_t sector, const char *why) {
    static int lines = 0;
    if (lines++ < 20) std::fprintf(stderr, "[disc] damaged directory '%s' at sector %u: %s (left out)\n", prefix.c_str(), sector, why);
}

void walk(std::uint32_t base, std::uint32_t lba, std::uint32_t size, const std::string &prefix, int depth, std::set<std::uint64_t> &seen) {
    if (depth > 16) return;
    // A directory that points back at itself or at a parent would be walked again and again: each extent is walked once.
    if (!seen.insert(std::uint64_t{base} + lba).second) return;
    if (lba > UINT32_MAX - base) return damaged(prefix, lba, "sector address overflow");
    if (size > kMaxDirectory) return damaged(prefix, base + lba, "too large");
    std::vector<std::uint8_t> data((size + kSector - 1) / kSector * kSector);
    if (!read(base + lba, static_cast<std::uint32_t>(data.size() / kSector), data.data())) return;
    std::size_t off = 0;
    while (off < size) {
        const std::uint8_t length = data[off];
        if (!length) {
            off = (off / kSector + 1) * kSector;
            continue;
        }
        // ISO 9660 (ECMA-119 9.1): a directory record is 33 bytes plus the name (at least one byte), all inside the directory.
        if (length < 34 || off + length > size) return damaged(prefix, base + lba, "a record runs past its end");
        const std::uint8_t *rec = &data[off];
        off += length;
        const std::uint8_t name_len = rec[32];
        if (33u + name_len > length) {
            damaged(prefix, base + lba, "a name runs past its record");
            continue;
        }
        std::string name(reinterpret_cast<const char *>(rec + 33), name_len);
        if (name_len == 1 && (name[0] == 0 || name[0] == 1)) continue;
        const auto semi = name.find(';');
        if (semi != std::string::npos) name = name.substr(0, semi);
        const std::string path = prefix + upper(name);
        const bool dir = rec[25] & 2;
        const auto start = u32(rec + 2);
        if (start > UINT32_MAX - base) {
            damaged(prefix, base + lba, "sector address overflow");
            continue;
        }
        const Entry entry{base + start, u32(rec + 10), dir};
        if (g_walking_layer1) {
            g_index1[path] = entry;
            g_index.emplace(path, entry);  // layer 0's entry wins
        } else {
            g_index[path] = entry;
        }
        if (dir) walk(base, start, entry.size, path + "/", depth + 1, seen);
    }
}

void index_layer(std::uint32_t pvd_sector, std::uint32_t base) {
    std::uint8_t pvd[kSector];
    if (!read(pvd_sector, 1, pvd) || std::memcmp(pvd, "\x01" "CD001", 6) != 0) return;
    const std::uint32_t root_lba = u32(pvd + 158);
    std::uint32_t root_size = u32(pvd + 166);
    if (root_size < 34 && root_lba <= UINT32_MAX - base) {
        std::uint8_t sec[kSector];
        if (read(base + root_lba, 1, sec) && sec[0] >= 34 && u32(sec + 2) == root_lba)
            root_size = u32(sec + 10);
    }
    std::set<std::uint64_t> seen;
    walk(base, root_lba, root_size, "", 0, seen);
}

void self_check();

}

namespace detail {
bool open_media(const std::string &path, std::span<const Volume> layout, std::uint64_t size) {
    const auto host = os::path(path);
    if (std::filesystem::is_directory(host)) {
        auto parts = std::make_shared<Volumes>(host, layout, size);
        const bool ok = open(path, size, [parts](auto at, void *out, auto bytes) {
            return parts->read(at, out, bytes);
        });
        g_native_data = ok;
        return ok;
    }
    auto file = std::make_shared<ImageFile>(path);
    return open(path, file->size(), [file](auto at, void *out, auto bytes) {
        return file->read(at, out, bytes);
    });
}
} // namespace detail

bool open(const std::string &name, std::uint64_t size, Reader reader, Probe probe) {
    g_reader = std::move(reader);
    g_probe = std::move(probe);
    g_size = size;
    g_layer1 = 0;  // a second image without a second layer must not keep the first one's
    g_index.clear();
    g_index1.clear();
    g_indexed = false;
    g_native_data = false;
    g_walking_layer1 = false;
    std::uint8_t pvd[kSector]{};
    if (size < 17 * kSector || !read(16, 1, pvd) || std::memcmp(pvd, "\x01" "CD001\x01", 7)) {
        g_reader = {};
        g_probe = {};
        g_size = 0;
        return false;
    }
    index_layer(16, 0);
    const std::uint32_t layer0 = u32(pvd + 80);
    const auto end = std::min<std::uint64_t>(std::uint64_t{layer0} + 64, g_size / kSector);
    for (std::uint64_t candidate = std::max(layer0, 17u); candidate < end && candidate <= UINT32_MAX; ++candidate) {
        const auto s = static_cast<std::uint32_t>(candidate);
        std::uint8_t probe[kSector];
        if (read(s, 1, probe) && std::memcmp(probe, "\x01" "CD001", 6) == 0) {
            g_layer1 = s - 16;
            g_walking_layer1 = true;
            index_layer(s, g_layer1);
            g_walking_layer1 = false;
            break;
        }
    }
    std::fprintf(stderr, "[disc] %s: %zu files, %llu sectors, layer 1 at %u\n", name.c_str(), g_index.size(),
                 static_cast<unsigned long long>(g_size / kSector), g_layer1);
    g_indexed = true;
    if (!os::env("PS2_DISC_CHECK").empty()) self_check();
    return true;
}

bool is_open() { return static_cast<bool>(g_reader); }

namespace {
std::size_t transfer(std::uint64_t offset, void *out, std::size_t want) {
    if (!want) return 0;
    const auto sector = offset / kSector;
    const auto count = (offset % kSector + want + kSector - 1) / kSector;
    const detail::TransferTimer timer("disc read", offset, want);
    const std::size_t got = g_reader ? g_reader(offset, out, want) : 0;
    if (got < want) std::memset(static_cast<std::uint8_t *>(out) + got, 0, want - got);
    // A game on a two-layer disc reads the second layer with the same sector numbers, which simply continue: the layer
    // boundary is not a gap in the image. PS2_TRACE_DISC=1 prints each layer 1 read.
    static const bool trace = !os::env("PS2_TRACE_DISC").empty();
    static std::uint32_t short_reads = 0, layer1_reads = 0;
    if (g_indexed && g_layer1 && sector + count > g_layer1 && (!layer1_reads++ || trace))
        std::fprintf(stderr, "[disc] read in layer 1: sector %llu count %llu (read %u)\n",
                     static_cast<unsigned long long>(sector), static_cast<unsigned long long>(count), layer1_reads);
    if (got < want && short_reads++ < 20)
        std::fprintf(stderr, "[disc] short read at offset %llu, %zu of %zu bytes (the rest is zero)\n",
                     static_cast<unsigned long long>(offset), got, want);
    return got;
}
}

bool read(std::uint32_t sector, std::uint32_t count, void *out) {
    if (!g_reader) return false;
    return !count || transfer(std::uint64_t{sector} * kSector, out, detail::sector_bytes(count)) != 0;
}

void read_bytes(std::uint64_t offset, void *out, std::size_t size) {
    transfer(offset, out, size);
}

void read_sectors(std::uint32_t sector, std::uint32_t count, const ByteSink &sink) {
    if (!count) return;
    // CDVD owners admit the destination span before scheduling. Read once
    // across volume boundaries and publish only when the entire span is ready.
    const auto size = detail::sector_bytes(count);
    detail::stage(size, sink, [&](void *out) {
        read_bytes(std::uint64_t{sector} * kSector, out, size);
    });
}

namespace {

// FNV-1a of one sector, to compare with the same sector read by another program (scripts/disc.py reads the image with
// plain Python). The 4 GiB line lies in the second layer of a two-layer disc, and a read there is the one a 32-bit offset
// would get wrong.
std::uint64_t checksum(std::uint32_t sector) {
    std::uint8_t data[kSector];
    read(sector, 1, data);
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const std::uint8_t b : data) h = (h ^ b) * 0x100000001B3ull;
    return h;
}

void self_check() {
    const std::uint32_t last = static_cast<std::uint32_t>(g_size / kSector ? g_size / kSector - 1 : 0);
    for (const std::uint32_t s : {0u, 16u, g_layer1, g_layer1 + 16u, (1u << 21) - 1u, 1u << 21, (1u << 21) + 1u, last})
        if (s <= last) std::fprintf(stderr, "[disc-check] sector %u fnv1a %016llx\n", s, static_cast<unsigned long long>(checksum(s)));
    for (const auto &[path, entry] : g_index)
        if (g_layer1 && !entry.directory && entry.sector >= g_layer1) {
            const std::uint32_t end = entry.sector + (entry.size ? (entry.size - 1) / kSector : 0);
            std::fprintf(stderr, "[disc-check] layer 1 file %s: sectors %u to %u, first %016llx, last %016llx\n", path.c_str(), entry.sector, end,
                         static_cast<unsigned long long>(checksum(entry.sector)), static_cast<unsigned long long>(checksum(end)));
        }
}

}

bool ready(std::uint32_t sector, std::uint32_t count) {
    return !g_probe || g_probe(static_cast<std::uint64_t>(sector) * kSector, detail::sector_bytes(count));
}

namespace {
std::string index_key(const std::string &raw) {
    std::string path = raw;
    const auto colon = path.find(':');
    if (colon != std::string::npos) path = path.substr(colon + 1);
    std::replace(path.begin(), path.end(), '\\', '/');
    const auto semi = path.find(';');
    if (semi != std::string::npos) path = path.substr(0, semi);
    while (!path.empty() && path.front() == '/') path.erase(path.begin());
    return upper(path);
}
}

std::optional<Entry> find(const std::string &raw) {
    auto it = g_index.find(index_key(raw));
    if (it == g_index.end()) return std::nullopt;
    return it->second;
}

std::optional<Entry> find(const std::string &raw, int layer) {
    if (layer != 0) {
        const auto it = g_index1.find(index_key(raw));
        if (it != g_index1.end()) return it->second;
    }
    return find(raw);  // layer 0, a one-layer disc, or a path only layer 0 has (as before)
}

namespace {

bool read_exact_file(const std::string &path, std::size_t limit, std::vector<std::uint8_t> &out, std::string &why) {
    out.clear();
    const auto entry = find(path);
    if (!entry || entry->directory) {
        why = path + ": file not found in the disc image";
        return false;
    }
    const std::uint64_t offset = std::uint64_t{entry->sector} * kSector;
    if (!entry->size || !detail::contains(g_size, offset, entry->size)) {
        why = path + ": empty, too large or outside the disc image";
        return false;
    }
    if (!detail::read_whole(entry->size, limit, out, [&](void *data, std::size_t bytes) {
            return transfer(offset, data, bytes);
        })) {
        why = path + (entry->size > limit ? ": empty, too large or outside the disc image" : ": short read from the disc image");
        return false;
    }
    return true;
}

std::string_view trim_boot_value(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    return begin == std::string_view::npos ? std::string_view{} : text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

}

bool read_file(const std::string &path, std::size_t limit, std::vector<std::uint8_t> &out) {
    std::string why;
    return read_exact_file(path, limit, out, why);
}

bool read_boot_program(std::string &program, std::string &why) {
    program.clear();
    why.clear();
    if (!is_open()) {
        why = "no disc image is open";
        return false;
    }
    // These are host allocation limits for untrusted file metadata, not PS2 hardware limits.
    std::vector<std::uint8_t> cnf;
    if (!read_exact_file("SYSTEM.CNF", 64u << 10, cnf, why)) return false;
    std::string_view text(reinterpret_cast<const char *>(cnf.data()), cnf.size());
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    text = text.substr(0, text.find('\0'));  // tolerate a padded configuration file
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        const auto equal = line.find('=');
        if (equal == std::string_view::npos || upper(std::string(trim_boot_value(line.substr(0, equal)))) != "BOOT2") continue;
        const auto value = trim_boot_value(line.substr(equal + 1));
        const auto colon = value.find(':');
        if (value.empty() || (colon != std::string_view::npos && upper(std::string(value.substr(0, colon))) != "CDROM0")) {
            why = "SYSTEM.CNF: BOOT2 must name a file on cdrom0";
            return false;
        }
        const std::string path(value);
        const auto member = find(path);
        if (!member || member->directory) {
            why = path + ": BOOT2 file is absent";
            return false;
        }
        program = path;
        if (colon == std::string_view::npos)
            program = std::string("cdrom0:") + ((path.front() == '\\' || path.front() == '/') ? "" : "\\") + path;
        return true;
    }
    why = "SYSTEM.CNF does not name a BOOT2 program";
    return false;
}

bool read_boot_elf(std::string &program, std::vector<std::uint8_t> &elf, std::string &why) {
    elf.clear();
    try {
        if (!read_boot_program(program, why)) return false;
        if (!read_exact_file(program, 128u << 20, elf, why) || elf.size() < 52 ||
            std::memcmp(elf.data(), "\x7F" "ELF\x01\x01", 6)) {
            if (why.empty()) why = program + ": not a little endian ELF32 file";
            program.clear();
            elf.clear();
            return false;
        }
        return true;
    } catch (const std::exception &error) {
        why = error.what();
        program.clear();
        elf.clear();
        return false;
    }
}

std::uint32_t layer1_start() { return g_layer1; }
std::uint64_t sector_count() { return g_size / kSector; }

}
