#pragma once

// Synthetic SIO2 and file-publication checks shared by the standalone
// ps2savetest binaries. Every mount runs in its own child process.
#include "iop/card_filesystem.hpp"
#include "iop/sio2.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <semaphore>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ps2::os {
static bool cut_before_publish = false;
static std::atomic<bool> pause_once{false};
static std::binary_semaphore staged{0}, resume{0};
void cut_before_publish_for_test() {
    if (cut_before_publish) std::_Exit(3);
    if (pause_once.exchange(false)) {
        staged.release();
        if (!resume.try_acquire_for(std::chrono::seconds(10))) std::_Exit(4);
    }
}
}

namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kCardBytes = 16384 * 528, kMarkerAt = 4000 * 528;
constexpr char kMarker[] = "PS2 card data written through SIO2";

#ifdef _WIN32
constexpr bool g_windows = true;  // the lock file is deleted when the run ends (elsewhere an empty one stays, unlocked)
#else
constexpr bool g_windows = false;
#endif

int failed = 0, checks = 0;
void check(bool ok, const std::string &message) {
    ++checks;
    if (!ok) {
        ++failed;
        std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    }
}

Bytes read_file(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
void write_file(const fs::path &p, const Bytes &data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}
Bytes pattern(std::size_t size, unsigned seed) {
    Bytes b(size);
    for (std::size_t i = 0; i < size; ++i) b[i] = static_cast<std::uint8_t>((i * 31 + seed * 7 + (i >> 9)) & 0xFF);
    return b;
}
// A card that passes the check of sio2.cpp, different for each seed: page 0 the superblock of a formatted 8 MB card, pages 1 to
// 200 and the marker page 4000 data, every one with the ECC mcman writes; the rest erased (0xFF), as on a card a game formatted
// and saved on.
Bytes valid_card(unsigned seed) {
    Bytes card(kCardBytes, 0xFF);
    const Bytes data = pattern(201 * 512, seed);
    for (std::size_t page = 0; page <= 201; ++page) {
        std::uint8_t *p = card.data() + (page == 201 ? kMarkerAt : page * 528);
        std::memcpy(p, data.data() + (page == 201 ? 1 : page) * 512, 512);
        if (page == 0) {
            const char magic[] = "Sony PS2 Memory Card Format 1.2.0.0";
            std::memcpy(p, magic, sizeof magic);
            const std::uint8_t sizes[12] = {0x00, 0x02, 2, 0, 16, 0, 0, 0xFF, 0x00, 0x20, 0x00, 0x00};  // page 512, 2 per cluster, 16 per block, 8192 clusters
            std::memcpy(p + 40, sizes, sizeof sizes);
        }
        ps2::iop::sio2::page_ecc(p, p + 512);
    }
    return card;
}
// Read only the marker while waiting for an atomic replacement. Keeping
// the old image open for a full scan can block the rename on Windows.
bool published_marker(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    char marker[sizeof kMarker]{};
    return in.seekg(kMarkerAt).read(marker, sizeof marker) && !std::memcmp(marker, kMarker, sizeof marker);
}
bool has_marker(const Bytes &card) {
    return card.size() == kCardBytes && std::memcmp(card.data() + kMarkerAt, kMarker, sizeof kMarker - 1) == 0;
}
// the card with the marker page (data and ECC) put back to what it was: equal to `before` when only the marker changed
bool same_but_marker(Bytes card, const Bytes &before) {
    if (card.size() != before.size() || card.size() < kMarkerAt + 528) return false;
    std::memcpy(card.data() + kMarkerAt, before.data() + kMarkerAt, 528);
    return card == before;
}
bool whole(const Bytes &card) { return ps2::iop::sio2::card_problem(card.data(), card.size()).empty(); }
// the files in a folder whose names start with `prefix`, by name
std::vector<fs::path> files_starting(const fs::path &dir, const std::string &prefix) {
    std::vector<fs::path> found;
    std::error_code error;
    for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error))
        if (it->path().filename().string().rfind(prefix, 0) == 0) found.push_back(it->path());
    std::sort(found.begin(), found.end());
    return found;
}

std::string g_self;

// runs this program as a child with the mode and the path; returns its exit code
int child(const char *mode, const fs::path &p) {
    const std::string where = p.string();
#ifdef _WIN32
    const std::string self = "\"" + g_self + "\"", quoted = "\"" + where + "\"";  // _spawnv joins the arguments with spaces
    const char *args[] = {self.c_str(), mode, quoted.c_str(), nullptr};
    std::fflush(nullptr);
    return static_cast<int>(_spawnv(_P_WAIT, g_self.c_str(), args));
#else
    std::fflush(nullptr);
    const pid_t pid = fork();
    if (pid < 0) return 128;
    if (pid == 0) {
        execl(g_self.c_str(), g_self.c_str(), mode, where.c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }
    int status = 0;
    pid_t waited;
    do { waited = waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
    if (waited != pid) return 128;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
#endif
}

Bytes card_packet(Bytes in, unsigned output) {
    using ps2::iop::sio2::write;
    write(0x1F808268, 0xC);
    write(0x1F808200, 2 | (static_cast<unsigned>(in.size()) << 8) | (output << 18));
    for (auto byte : in) write(0x1F808260, byte);
    Bytes out(output);
    for (auto &byte : out) byte = ps2::iop::sio2::read(0x1F808264);
    const auto ack = in[1] == 0x42 || in[1] == 0x43 ? 2 : output - 2;
    if (out[ack] != 0x2B || out.back() != 0x55) throw std::runtime_error("SIO2: no memory card acknowledgment");
    return out;
}

Bytes card_page(unsigned page, Bytes bytes = {}, bool damage_ecc = false) {
    if (page >= 16384) throw std::runtime_error("page out of range");
    const bool writing = !bytes.empty();
    card_packet({0x81, static_cast<std::uint8_t>(writing ? 0x22 : 0x23), static_cast<std::uint8_t>(page),
                 static_cast<std::uint8_t>(page >> 8), 0, 0, 0, 0, 0}, 9);
    if (writing) {
        bytes.resize(528);
        ps2::iop::sio2::page_ecc(bytes.data(), bytes.data() + 512);
        // Deterministically uncorrectable. Merely changing the marker while
        // keeping old ECC can accidentally produce the same parity.
        if (damage_ecc) { bytes[512] ^= 1; bytes[513] ^= 1; }
    }
    for (unsigned pos = 0; pos < 528; pos += 128) {
        const auto n = static_cast<std::uint8_t>(std::min(128u, 528 - pos));
        if (writing) {
            Bytes in{0x81, 0x42, n};
            in.insert(in.end(), bytes.begin() + pos, bytes.begin() + pos + n);
            std::uint8_t sum = 0;
            for (unsigned i = pos; i < pos + n; ++i) sum ^= bytes[i];
            in.insert(in.end(), {sum, 0, 0});
            card_packet(std::move(in), n + 6);
        } else {
            const Bytes out = card_packet({0x81, 0x43, n}, n + 6);
            std::uint8_t sum = 0;
            for (unsigned i = 0; i < n; ++i) sum ^= out[4 + i];
            if (sum != out[4 + n]) throw std::runtime_error("SIO2: wrong read checksum");
            bytes.insert(bytes.end(), out.begin() + 4, out.begin() + 4 + n);
        }
    }
    bytes.resize(512);
    return bytes;
}

// Guest-side filesystem observer using the actual SIO2 card packets, not card_image() or a raw image patch. It walks the
// superblock, indirect FAT, FAT and directory, appends a file to the initially empty root, and follows the links on readback.
bool card_fs(bool save) {
    const auto word = [](const Bytes &p, unsigned at) {
        std::uint32_t w = 0;
        for (unsigned i = 0; i < 4; ++i) w |= static_cast<std::uint32_t>(p.at(at + i)) << (8 * i);
        return w;
    };
    const auto put = [](Bytes &p, unsigned at, std::uint32_t w) {
        for (unsigned i = 0; i < 4; ++i) p.at(at + i) = static_cast<std::uint8_t>(w >> (8 * i));
    };
    const Bytes super = card_page(0);
    if (std::memcmp(super.data(), "Sony PS2 Memory Card Format ", 28) || word(super, 40) != 0x00020200) return false;
    const unsigned alloc = word(super, 52), root = word(super, 60), end = word(super, 56);
    if (alloc >= 8192 || end < 3 || end > 8192 - alloc || root >= 128) return false;
    const unsigned indirect = word(super, 80);
    if (!indirect || indirect >= alloc) return false;
    const unsigned fat_cluster = word(card_page(2 * indirect), 0);
    if (!fat_cluster || fat_cluster >= alloc) return false;
    const unsigned fat = 2 * fat_cluster;
    Bytes entries = card_page(fat), dot = card_page(2 * (alloc + root));
    const Bytes payload = pattern(512, 77);
    constexpr char name[] = "PC-SAVE-TEST";
    if (save) {
        if (word(dot, 4) != 2 || word(entries, 4 * root) != 0xFFFFFFFF) return false;
        unsigned free[2] = {}, count = 0;
        for (unsigned i = 0; i < std::min(end, 128u) && count < 2; ++i)
            if (word(entries, i * 4) == 0x7FFFFFFF) free[count++] = i;
        if (count != 2) return false;
        Bytes file(512, 0);
        put(file, 0, 0x8497);  // exists, regular file, read/write/execute
        put(file, 4, static_cast<std::uint32_t>(payload.size()));
        put(file, 16, free[1]);
        std::memcpy(file.data() + 64, name, sizeof name);
        put(dot, 4, 3);
        put(entries, 4 * root, 0x80000000 | free[0]);
        for (unsigned n : free) put(entries, 4 * n, 0xFFFFFFFF);
        card_page(fat, entries);
        card_page(2 * (alloc + root), dot);
        card_page(2 * (alloc + free[0]), file);
        card_page(2 * (alloc + free[1]), payload);
        return ps2::flush_memory_card(false);
    }
    const std::uint32_t next = word(entries, 4 * root);
    if (word(dot, 4) != 3 || !(next & 0x80000000) || (next & 0x7FFFFFFF) >= std::min(end, 128u)) return false;
    const Bytes file = card_page(2 * (alloc + (next & 0x7FFFFFFF)));
    const unsigned cluster = word(file, 16);
    return (word(file, 0) & 0x8010) == 0x8010 && word(file, 4) == payload.size() &&
           !std::memcmp(file.data() + 64, name, sizeof name) && cluster < std::min(end, 128u) &&
           word(entries, 4 * cluster) == 0xFFFFFFFF && card_page(2 * (alloc + cluster)) == payload;
}

int guest_card_child(bool save) {
    try { return card_fs(save) ? 0 : 1; }
    catch (const std::exception &e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
}

// The child mounts an isolated card and writes through the same command
// handler as the game. No test switch is needed in the player.
int run_child(const std::string &mode, const std::string &card) {
    ps2::g_options.memcard_path = card;
    ps2::os::cut_before_publish = mode == "cut-card" || mode == "cut-file";
    if (mode == "cut-file") {
        const char text[] = "the new file";
        return ps2::os::replace_file(card, text, sizeof text - 1) ? 0 : 1;  // never returns: cut before the rename
    }
    ps2::iop::sio2::reset();
    if (mode == "guest-card-save" || mode == "guest-card-read")
        return guest_card_child(mode == "guest-card-save");
    if (mode == "no-card") {
        Bytes image;
        return ps2::iop::sio2::card_image(image, true) ? 1 : 0;
    }
    const bool retry_damaged_write = mode == "retry-raw-card";
    const auto path = ps2::os::path(card);
    const Bytes before = retry_damaged_write ? read_file(path) : Bytes{};
    try {
        auto page = card_page(4000);
        std::memcpy(page.data(), kMarker, sizeof kMarker);
        card_page(4000, std::move(page), mode == "raw-card" || retry_damaged_write);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    if (mode == "card-backup-window") {
        ps2::flush_memory_card(false);
        const Bytes first = read_file(path);
        if (!whole(first) || !has_marker(first)) return 1;
        const fs::path backups = path.parent_path() / "card.backups";
        if (fs::is_regular_file(backups)) fs::remove(backups);  // the temporary filesystem error is gone
        for (unsigned i = 1; i <= 2; ++i) {
            auto page = card_page(4000);
            page[0] = static_cast<std::uint8_t>(i);
            card_page(4000, std::move(page));
            ps2::flush_memory_card(false);
            const Bytes live = read_file(path);
            if (!whole(live) || live[kMarkerAt] != i) return 1;
        }
        const auto copies = files_starting(backups, "card_");
        return copies.size() == 1 && read_file(copies.front()) == first ? 0 : 1;
    }
    if (retry_damaged_write) {
        if (ps2::flush_memory_card(false) || !ps2::memory_card_write_failed()) return 1;
        if (read_file(path) != before || !fs::remove(path.parent_path() / "card.backups")) return 1;
        // The in-memory card must remain dirty after the refused publication.
        if (!ps2::flush_memory_card(false) || ps2::memory_card_write_failed()) return 1;
        const Bytes after = read_file(path);
        return has_marker(after) && !whole(after) ? 0 : 1;
    }
    if (mode == "snapshot-card") {
        // Stall the first backup before the writer starts reading its COW
        // blocks for publication. The game must still be able to edit them.
        const auto caller = std::this_thread::get_id();
        std::atomic<unsigned> notices{0};
        ps2::g_options.on_memcard_saved = [&] {
            if (std::this_thread::get_id() != caller) std::_Exit(5);
            ++notices;
        };
        ps2::os::pause_once = true;
        for (int frame = 0; frame < 50; ++frame) ps2::iop::sio2::flush_cards();
        if (!ps2::os::staged.try_acquire_for(std::chrono::seconds(5))) return 1;
        Bytes first, second;
        if (!ps2::memory_card_image(first, true) || !has_marker(first)) return 1;
        // The last page of the preceding erase block ends with 16 spare
        // bytes. A packet straddling that boundary must detach both blocks.
        card_packet({0x81, 0x22, 3999 & 255, 3999 >> 8, 0, 0, 0, 0, 0}, 9);
        Bytes packet{0x81, 0x42, 128};
        packet.insert(packet.end(), 128, 0xff);
        packet.insert(packet.end(), {0, 0, 0});
        for (unsigned i = 0; i < 4; ++i) card_packet(packet, 134);
        packet = {0x81, 0x42, 17};
        packet.insert(packet.end(), 16, 0xff);
        packet.insert(packet.end(), {0x37, 0x37, 0, 0});
        card_packet(packet, 23);
        if (card_page(4000)[0] != 0x37) return 1;
        card_packet({0x81, 0x21, 4000 & 255, 4000 >> 8, 0, 0, 0, 0, 0}, 9);
        card_packet({0x81, 0x82, 0, 0, 0}, 5);
        if (card_page(4000) != Bytes(512, 0xff)) return 1;
        card_page(4000, Bytes(512, 0x37));
        ps2::iop::sio2::reset();
        if (!ps2::memory_card_image(second, true) || second[kMarkerAt] != 0x37 || !whole(second)) return 1;
        if (ps2::save_memory_card_after_crash(nullptr) != 1 || read_file(path.parent_path() / "card.crash.ps2") != second) return 1;
        for (int frame = 0; frame < 50; ++frame) ps2::iop::sio2::flush_cards();
        if (notices || has_marker(read_file(path))) return 1;
        ps2::os::resume.release();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!published_marker(path)) {
            if (std::chrono::steady_clock::now() >= deadline) return 1;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (read_file(path) != first) return 1;
        if (!ps2::iop::sio2::flush_cards_now(false) || !ps2::iop::sio2::flush_cards_now(false)) return 1;
        ps2::g_options.on_memcard_saved = {};
        return notices == 2 && read_file(path) == second ? 0 : 1;
    }
    if (mode == "quiet-card") {
        for (int frame = 0; frame < 49; ++frame) ps2::iop::sio2::flush_cards();
        if (has_marker(read_file(path))) return 1;
        ps2::iop::sio2::flush_cards();
        // No shutdown flush or additional quiet ticks may be necessary.
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!published_marker(path) && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return has_marker(read_file(path)) ? 0 : 1;
    }
    if (mode == "crash-card") return ps2::save_memory_card_after_crash(nullptr) == 1 ? 0 : 1;
    ps2::flush_memory_card(false);
    return 0;
}

fs::path g_work;
int g_case = 0;
fs::path fresh_folder() {
    const fs::path dir = g_work / ("case" + std::to_string(++g_case));
    fs::create_directories(dir);
    return dir;
}

// The adapter checks whether a rejected mount may use a separate card
// and how to preserve a damaged image without a usable backup.
void check_unusable(const fs::path &card, const std::string &what, const Bytes &earlier = {});
void check_damaged(const fs::path &card, const Bytes &damage);
void game_folders();

void bad_card(const char *what, const Bytes &content) {
    const auto card = fresh_folder() / "card.ps2";
    write_file(card, content);
    check_unusable(card, what);
    check(read_file(card) == content, std::string(what) + ": the card file is byte for byte as it was");
}

void card_cases() {
    {
        const auto card = fresh_folder() / "existing.ps2";
        write_file(card, ps2::card::formatted_card());
        check(child("guest-card-save", card) == 0 && child("guest-card-read", card) == 0,
              "SIO2 guest creates a file on a formatted card and reads it after relaunch");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        check(child("card", card) == 0 && has_marker(read_file(card)), "no card file: a new card is written");
        check(!fs::exists(dir / "card.fresh.ps2") && !fs::exists(dir / "card.ps2.tmp"), "no card file: no other file is left");
        check(!fs::exists(dir / "card.ps2.lock") || !g_windows, "no card file: the lock file is gone after the run");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        const Bytes before = valid_card(1);
        write_file(card, before);
        check(child("card", card) == 0, "valid card: the run ended normally");
        const Bytes after = read_file(card);
        check(has_marker(after) && same_but_marker(after, before), "valid card: only the changed page is different");
        check(!fs::exists(dir / "card.fresh.ps2"), "valid card: no fresh card is made");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        write_file(card, valid_card(91));
        check(child("quiet-card", card) == 0, "dirty card is persisted asynchronously after 50 quiet frames");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        write_file(card, valid_card(92));
        check(child("snapshot-card", card) == 0, "single writer: snapshot, live edits, reset, crash copy and final barrier");
    }
    bad_card("short file", pattern(1000, 2));
    bad_card("raw image without ECC", pattern(16384 * 512, 3));
    bad_card("too long", pattern(kCardBytes + 528, 4));
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        write_file(card, Bytes());  // an empty file holds no saves: it becomes a new card
        check(child("card", card) == 0 && has_marker(read_file(card)), "empty file: a new card is written into it");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        fs::create_directories(card / "inside");
        check_unusable(card, "a folder");
        check(fs::is_directory(card / "inside"), "a folder: it is still there");
    }
    {
        // a valid card that another program holds open so that nobody else can read it (Windows), or that may not be read (others)
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        const Bytes before = valid_card(5);
        write_file(card, before);
#ifdef _WIN32
        int fd = -1;
        _wsopen_s(&fd, card.c_str(), _O_RDONLY | _O_BINARY, _SH_DENYRW, _S_IREAD);
        const bool locked = fd >= 0;
#else
        chmod(card.c_str(), 0);
        const bool locked = access(card.c_str(), R_OK) != 0;  // root may read it anyway: then the case says nothing
#endif
        if (locked) check_unusable(card, "unreadable card");
#ifdef _WIN32
        if (fd >= 0) _close(fd);
#else
        chmod(card.c_str(), 0644);
#endif
        check(!locked || read_file(card) == before, "unreadable card: the card file is byte for byte as it was");
        if (!locked) std::fprintf(stderr, "note: the unreadable-card case was left out (the file could still be read)\n");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", fresh = dir / "card.fresh.ps2";
        const Bytes bad = pattern(1000, 6), earlier = valid_card(7);
        write_file(card, bad);
        write_file(fresh, earlier);
        check_unusable(card, "earlier fresh card", earlier);
        check(read_file(card) == bad, "earlier fresh card: the bad card file is as it was");
    }
    {
        // both unusable: no card in the slot, nothing is written
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", fresh = dir / "card.fresh.ps2";
        const Bytes bad = pattern(1000, 8), bad_fresh = pattern(2000, 9);
        write_file(card, bad);
        write_file(fresh, bad_fresh);
        check(child("no-card", card) == 0, "both unusable: no card is mounted");
        check(read_file(card) == bad && read_file(fresh) == bad_fresh, "both unusable: neither file was changed");
    }
    {
        // the card write is cut off right before the rename: the old card is whole
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        const Bytes before = valid_card(10);
        write_file(card, before);
        // Preseed the identical backup so the fault hits publication of the
        // actual updated card, not the preceding backup rename.
        fs::create_directory(dir / "card.backups");
        write_file(dir / "card.backups/card_latest.ps2", before);
        check(child("cut-card", card) == 3, "card write cut before the rename: the run was cut off there");
        check(read_file(card) == before, "card write cut before the rename: the old card file is whole");
        const auto staged = read_file(dir / "card.ps2.tmp");
        check(has_marker(staged) && whole(staged) && same_but_marker(staged, before),
              "card write cut before the rename: the new image was fully staged");
    }
    {
        // after a crash the newest card goes to card.crash.ps2, the card file is not touched
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        const Bytes before = valid_card(11);
        write_file(card, before);
        check(child("crash-card", card) == 0, "crash: the copy was written");
        check(read_file(card) == before, "crash: the card file is byte for byte as it was");
        const Bytes copy = read_file(dir / "card.crash.ps2");
        check(has_marker(copy) && same_but_marker(copy, before), "crash: card.crash.ps2 holds the newest card");
    }
}

// A damaged card file is replaced by the newest good backup, and kept beside it as card.damaged-<time>.ps2 (an empty one has
// nothing to keep).
void damaged_case(const std::string &what, const Bytes &damage) {
    const fs::path dir = fresh_folder(), card = dir / "card.ps2", backups = dir / "card.backups";
    fs::create_directories(backups);
    const Bytes good = valid_card(60), older = valid_card(61);
    write_file(backups / "card_2000-01-01_00-00-00.ps2", older);
    fs::last_write_time(backups / "card_2000-01-01_00-00-00.ps2", fs::file_time_type::clock::now() - std::chrono::hours(2));
    write_file(backups / "card_2000-01-01_00-00-01.ps2", good);
    write_file(card, damage);
    check(child("card", card) == 0, what + ": the run ended normally");
    const Bytes now = read_file(card);
    check(has_marker(now) && same_but_marker(now, good), what + ": the card was restored from the newest backup, and the game's save is on it");
    const std::vector<fs::path> aside = files_starting(dir, "card.damaged-");
    if (damage.empty()) check(aside.empty(), what + ": nothing was kept aside");
    else check(aside.size() == 1 && read_file(aside[0]) == damage, what + ": the damaged file is kept byte for byte");
    check(!fs::exists(dir / "card.fresh.ps2"), what + ": no fresh card was needed");
}

// The check of a card, the backups and the lock.
void guard_cases() {
    for (bool blocked : {false, true}) {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        if (blocked) {
            write_file(card, valid_card(93));
            write_file(dir / "card.backups", {1});  // first backup cannot be published
        }
        check(child("card-backup-window", card) == 0, blocked ?
              "backup cooldown: first save after temporary backup failure preserves the previous card" :
              "backup cooldown: first replacement of a newly created card preserves the previous card");
    }
    {
        Bytes card = valid_card(20);
        check(whole(card), "check: a formatted card with the right ECC passes");
        check(whole(Bytes(kCardBytes, 0xFF)), "check: a blank card passes");
        check(!whole(Bytes(kCardBytes, 0x00)), "check: a card of zeros fails");
        card[5 * 528 + 100] ^= 0x10;
        check(whole(card), "check: one wrong bit in a page passes (a card repairs it)");
        card[5 * 528 + 512] ^= 0x01;  // two wrong bits in the ECC of the first 128 bytes: more than a card can repair
        card[5 * 528 + 513] ^= 0x01;
        check(!whole(card), "check: two wrong bits in a page fail");
        Bytes no_magic = valid_card(21);
        no_magic[0] = 'X';
        ps2::iop::sio2::page_ecc(no_magic.data(), no_magic.data() + 512);
        check(!whole(no_magic), "check: a page 0 that is not a superblock fails");
    }
    {
        // each run copies the card file into card.backups before it first replaces it; the same card is not copied twice
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", backups = dir / "card.backups";
        const Bytes before = valid_card(22);
        write_file(card, before);
        check(child("card", card) == 0, "backups: the first run ended normally");
        std::vector<fs::path> made = files_starting(backups, "card_");
        check(made.size() == 1 && read_file(made[0]) == before, "backups: the first run kept the card as it was");
        const Bytes after = read_file(card);
        check(child("card", card) == 0, "backups: the second run ended normally");
        made = files_starting(backups, "card_");
        check(made.size() == 2 && (read_file(made[0]) == after || read_file(made[1]) == after), "backups: the second run kept the card the first one wrote");
        check(child("card", card) == 0 && files_starting(backups, "card_").size() == 2, "backups: a card the same as the newest copy is not copied again");
        check(read_file(card) == after, "backups: the card file is the newest card");
    }
    {
        // the newest 10 copies are kept
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", backups = dir / "card.backups";
        fs::create_directories(backups);
        const auto old = fs::file_time_type::clock::now() - std::chrono::hours(48);
        for (unsigned i = 0; i < 12; ++i) {
            const fs::path copy = backups / ("card_2000-01-01_00-00-" + std::to_string(10 + i) + ".ps2");
            write_file(copy, valid_card(30 + i));
            fs::last_write_time(copy, old + std::chrono::minutes(i));
        }
        write_file(card, valid_card(50));
        check(child("card", card) == 0, "pruning: the run ended normally");
        const std::vector<fs::path> left = files_starting(backups, "card_");
        bool newest_kept = false;
        for (const fs::path &p : left) newest_kept = newest_kept || read_file(p) == valid_card(50);
        const bool oldest_gone = !fs::exists(backups / "card_2000-01-01_00-00-10.ps2") && !fs::exists(backups / "card_2000-01-01_00-00-11.ps2") &&
                                 !fs::exists(backups / "card_2000-01-01_00-00-12.ps2");
        check(left.size() == 10 && newest_kept && oldest_gone, "pruning: the newest 10 copies are kept, the oldest go");
    }
    damaged_case("card of zeros", Bytes(kCardBytes, 0x00));
    {
        Bytes cut = valid_card(62);
        std::fill(cut.begin() + 100 * 528, cut.end(), 0x00);  // the end of a file that a power cut left as zeros
        damaged_case("card zeroed from page 100", cut);
    }
    {
        const Bytes whole_card = valid_card(63);
        damaged_case("card cut short", Bytes(whole_card.begin(), whole_card.begin() + 4096 * 528));
    }
    damaged_case("empty card file", Bytes());
    {
        // the newest backup is damaged too: the one before it is used
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", backups = dir / "card.backups";
        fs::create_directories(backups);
        const Bytes good = valid_card(64);
        write_file(backups / "card_2000-01-01_00-00-00.ps2", good);
        fs::last_write_time(backups / "card_2000-01-01_00-00-00.ps2", fs::file_time_type::clock::now() - std::chrono::hours(2));
        write_file(backups / "card_2000-01-01_00-00-01.ps2", Bytes(kCardBytes, 0x00));
        write_file(card, Bytes(kCardBytes, 0x00));
        check(child("card", card) == 0 && same_but_marker(read_file(card), good), "damaged backup: the older good backup is used");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        Bytes damage = valid_card(65);
        damage[7 * 528 + 512] ^= 0x01;
        damage[7 * 528 + 513] ^= 0x01;
        check(!whole(damage), "damaged, no backup: the card is damaged");
        write_file(card, damage);
        check_damaged(card, damage);
    }
    {
        const auto dir = fresh_folder(), card = dir / "card.ps2";
        fs::create_directory(dir / "card.ps2.lock");
        check(child("no-card", card) == 0 && !fs::exists(card), "unusable lock: no unlocked writes");
    }
    {
        // the game's card fails the check when it is written (a page cut in the middle): the file it replaces is copied first, and
        // the next run goes back to that copy
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", backups = dir / "card.backups";
        const Bytes before = valid_card(66);
        write_file(card, before);
        check(child("raw-card", card) == 0, "broken write: the run ended normally");
        const std::vector<fs::path> made = files_starting(backups, "card_");
        check(made.size() == 1 && read_file(made[0]) == before, "broken write: the whole card was copied before it was replaced");
        check(!whole(read_file(card)), "broken write: the card file holds what the game had");
        check(child("card", card) == 0 && same_but_marker(read_file(card), before), "broken write: the next run went back to the whole card");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", backups = dir / "card.backups";
        const Bytes before = valid_card(98);
        write_file(card, before);
        write_file(backups, {1});  // A regular file prevents creation of the backup directory.
        check(child("retry-raw-card", card) == 0,
              "blocked backup: preserve the whole card until the next flush can back it up");
        const std::vector<fs::path> made = files_starting(backups, "card_");
        check(made.size() == 1 && read_file(made[0]) == before,
              "backup retry: the original bytes are kept before a damaged update");
    }
    {
        const fs::path dir = fresh_folder(), card = dir / "card.ps2";
        write_file(card, valid_card(99));
        write_file(dir / "card.backups", {1});
        check(child("card", card) == 0 && has_marker(read_file(card)) && whole(read_file(card)),
              "blocked backup: a valid card update can still be published");
    }
    {
        // a run holds the card (its lock file): a second run gets no card and writes nothing
        const fs::path dir = fresh_folder(), card = dir / "card.ps2", lock = dir / "card.ps2.lock";
        const Bytes before = valid_card(67);
        write_file(card, before);
#ifdef _WIN32
        int fd = -1;
        _wsopen_s(&fd, lock.c_str(), _O_RDWR | _O_CREAT | _O_BINARY, _SH_DENYRW, _S_IREAD | _S_IWRITE);
        const bool held = fd >= 0;
#else
        const int fd = open(lock.c_str(), O_RDWR | O_CREAT, 0644);
        const bool held = fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;
#endif
        check(held, "lock: the test holds the lock file");
        check(child("no-card", card) == 0, "lock: the second run cannot mount the card");
        check(read_file(card) == before && !fs::exists(dir / "card.fresh.ps2") && !fs::exists(dir / "card.backups"), "lock: the second run wrote nothing");
#ifdef _WIN32
        if (fd >= 0) _close(fd);
        fs::remove(lock);
#else
        if (fd >= 0) close(fd);
#endif
        check(child("card", card) == 0 && has_marker(read_file(card)), "lock: once it is free, a run uses the card again");
    }
}

// os::replace_file, which writes save states (system.cpp save_state) and the card
void file_cases() {
    const fs::path dir = fresh_folder(), target = dir / "state.p2s";
    const Bytes before = pattern(300000, 12);
    write_file(target, before);
    check(child("cut-file", target) == 3, "state write cut before the rename: the run was cut off there");
    check(read_file(target) == before, "state write cut before the rename: the old file is whole");

    check(fs::exists(dir / "state.p2s.tmp"), "state write cut before the rename: the new bytes were in the temporary file");
    fs::remove(dir / "state.p2s.tmp");  // what the cut left; the next write would overwrite it
    fs::create_directories(dir / "state.p2s.tmp");  // the temporary file cannot be made (as on a full or read-only disk)
    const Bytes next = pattern(5000, 13);
    std::string why;
    check(!ps2::os::replace_file(target.string(), next.data(), next.size(), &why) && !why.empty(), "write that cannot start: it fails and says why");
    check(read_file(target) == before, "write that cannot start: the old file is whole");
    fs::remove_all(dir / "state.p2s.tmp");

    check(ps2::os::replace_file(target.string(), next.data(), next.size(), &why), "normal write: it succeeds");
    check(read_file(target) == next, "normal write: the new content is there");
    check(!fs::exists(dir / "state.p2s.tmp"), "normal write: no temporary file is left");
}

// Assemble the wire bytes independently of the SIO2 writer. Each adapter
// provides its control-bank order, pad records and DMA length unit.
void serial_checkpoint(const std::array<std::uint32_t, 8> &controls, const Bytes &pads, std::uint32_t block_size) {
    namespace sio = ps2::iop::sio2;
    const auto dma = 123 + pads.size();
    Bytes image(dma + 2 * 16 + 8 + 1);  // Two DMA records, 64-bit card address and terminator.
    std::memcpy(image.data(), "sio2", 4);
    const auto word = [&](std::size_t at, std::uint32_t value) {
        std::memcpy(image.data() + at, &value, 4);
    };
    word(8, (4u << 8) | (9u << 18));
    for (unsigned i = 0; i < controls.size(); ++i) word(72 + 4 * i, controls[i]);
    word(112, 3);
    image[116] = 1;
    image[117] = 0x4c;  // A mode query still waiting for its fourth byte.
    std::copy(pads.begin(), pads.end(), image.begin() + 123);
    image[dma] = 1;
    word(dma + 4, 0x1200);
    word(dma + 8, block_size);
    word(dma + 12, 2);
    image.back() = 0x55;
    sio::reset();
    ps2::state::Reader restore(image.data(), image.size());
    sio::state(restore);
    restore.require_end();
    ps2::state::Writer saved;
    sio::state(saved);
    check(saved.out == image, "SIO2 checkpoint preserves byte layout");
    for (unsigned i = 0; i < 4; ++i)
        check(sio::read(0x1f808240 + 8 * i) == 0x100 + i && sio::read(0x1f808244 + 8 * i) == 0x104 + i,
              "SIO2 control banks restore in hardware order");
    sio::write(0x1f808260, 1);
    for (unsigned expected : {0xffu, 0x41u, 0x5au, 0u, 0u, 0u, 7u, 0u, 0u})
        check(sio::read(0x1f808264) == expected, "SIO2 resumes partial mode query");
    sio::reset();
}

// A recognizable state prefix with a complete zeroed EE image but no final
// tag used to overwrite live registers and RAM before the reader failed.
void damaged_state() {
    Bytes image(ps2::kRamSize + ps2::kScratchpadSize + sizeof(ps2::Cpu) + 4096);
    std::memcpy(image.data(), "PS2STATE", 8);
    std::memcpy(image.data() + 8, &ps2::state::current_version, 4);
    std::memcpy(image.data() + 12, "at1res", 6);
    constexpr std::size_t reserved_bytes = 4 + 64 + 64 * 6 * 4;
    std::memcpy(image.data() + 20 + reserved_bytes, "ee", 2);
    ps2::g_cpu.pc = 0x123450;
    ps2::g_ram[0] = 0xA1;
    ps2::g_spr[0] = 0xB2;
    for (const auto size : {std::size_t{4096}, image.size()}) {
        check(!ps2::load_state(image.data(), size) && ps2::g_cpu.pc == 0x123450 &&
              ps2::g_ram[0] == 0xA1 && ps2::g_spr[0] == 0xB2,
              "truncated or unterminated save refused before replacing the EE");
    }
}

int run_save_tests(int argc, char **argv, void (*extra_cases)()) {
    if (argc == 3 && std::string(argv[1]).find("card") != std::string::npos) return run_child(argv[1], argv[2]);
    if (argc == 3 && std::string(argv[1]) == "cut-file") return run_child(argv[1], argv[2]);
    g_self = fs::absolute(argv[0]).string();
#ifdef _WIN32
    if (g_self.size() < 4 || g_self.substr(g_self.size() - 4) != ".exe") g_self += ".exe";
#endif
    // Only delete this invocation's directory. The caller may pass a
    // shared scratch root, even when running both adapters concurrently.
    const auto root = argc > 1 ? fs::absolute(argv[1]) : fs::temp_directory_path();
    fs::create_directories(root);
    do {
        g_work = root / ("ps2savetest-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    } while (!fs::create_directory(g_work));
    std::error_code error;
    game_folders();
    card_cases();
    guard_cases();
    damaged_state();
    extra_cases();
    file_cases();
    std::printf("save files: %d of %d checks passed, %d failed\n", checks - failed, checks, failed);
    if (!failed) fs::remove_all(g_work, error);
    return failed ? 1 : 0;
}

} // namespace
