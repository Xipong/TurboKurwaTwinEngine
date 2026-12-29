#include "sio2.hpp"
#include "iop/sio2_device.hpp"
#include "ps2/sio2_ports.hpp"

#include "iop/iop_hw.hpp"
#include "iop/iop.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"

#include "ps2/state.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace ps2::iop::sio2 {

namespace {

constexpr auto kPageBytes=card::Image::page_bytes, kPages=card::Image::page_count, kBlockPages=card::Image::block_pages;
constexpr std::size_t kCardBytes = static_cast<std::size_t>(kPageBytes) * kPages;

struct Card {
    std::atomic<bool> present{false};
    bool looked = false;  // the card file was looked at (once per run: a game resets the IOP several times while it boots)
    std::string file;     // path locked by the mount owner
    std::string crash_file;  // where the card goes after a crash (never over `file`)
    os::FileLock owner;
    // Set only when the previous on-disk card has a verified or newly published backup.
    std::optional<std::chrono::steady_clock::time_point> backup_time;
    card::Image data;
    std::size_t address = 0;
    std::uint8_t term = 0x55;
    // Guard the live image and its revision. Filesystem work never holds
    // this lock; the single writer owns an immutable snapshot instead.
    std::mutex lock;
    std::uint64_t revision{};
    std::atomic<bool> dirty{false};
    std::atomic<bool> write_failed{false};
    std::atomic<std::uint32_t> quiet{0};  // frames since the last change; the file is written after 50
    std::uint64_t reads = 0, writes = 0, erases = 0, reported = 0;  // pages read, pages written, blocks erased (one line at the end of the run)
    std::uint64_t file_reads = 0, file_changes = 0, file_reported = 0;
    // The image lock also serializes admission to the single disk writer.
    std::uint64_t writer_revision{};
    std::atomic<unsigned> saved_notices{};
    CardWriteReceipt writer;
    ~Card() { if(writer.valid())writer.wait(); }

    void changed() {
        ++revision;
        quiet = 0;
        dirty = true;
    }
};

constexpr std::uint32_t kConfigBase = 0x1F808200u;
Transport bus;
Card g_card;

void no_device() { bus.stat |= 0xC000u | (0x10000u << (bus.index & 15u)); }

// PS2_PAD_LOG=1: what the game's pad driver asks of a controller port. Every command except the poll (0x42) is printed once
// per use with its argument bytes and the mode the pad is in afterwards, and so is the first poll after the mode changed, with
// the number of polls before it.
bool pad_log() {
    static const bool on = [] {
        const std::string value = os::env("PS2_PAD_LOG");
        return !value.empty() && value != "0";
    }();
    return on;
}

const char *pad_mode_name(std::uint8_t mode, bool config) {
    if (config) return "config mode";
    return mode == kPressure ? "analog with pressure" : mode == kAnalog ? "analog" : "digital";
}

void log_pad_command(int port, std::uint8_t cmd, const std::vector<std::uint8_t> &in, const Pad &p) {
    static std::uint64_t polls[2] = {};
    static int last_poll_mode[2] = {-1, -1};
    const int mode = p.config ? kConfig : p.mode;
    if (cmd == 0x42) {
        ++polls[port];
        if (last_poll_mode[port] == mode) return;
        last_poll_mode[port] = mode;
        std::fprintf(stderr, "[pad] frame %llu port %d poll: pad is in %s (id %02X), %llu polls so far\n", static_cast<unsigned long long>(ps2::frames_run()), port + 1,
                     pad_mode_name(p.mode, p.config), mode, static_cast<unsigned long long>(polls[port]));
        return;
    }
    static const char *const kNames[] = {"0x40 ?", "0x41 query poll mask", "0x42 poll", "0x43 config mode", "0x44 set mode", "0x45 query model", "0x46 query act",
                                         "0x47 query comb", "0x48 ?", "0x49 ?", "0x4A ?", "0x4B ?", "0x4C query mode", "0x4D motor mapping", "0x4E ?", "0x4F pressure mode"};
    char args[32] = {};
    for (std::size_t i = 3; i < in.size() && i < 9; ++i) std::snprintf(args + (i - 3) * 3, 4, "%02X ", in[i]);
    std::fprintf(stderr, "[pad] frame %llu port %d command %s %s-> %s%s\n", static_cast<unsigned long long>(ps2::frames_run()), port + 1,
                 cmd >= 0x40 && cmd <= 0x4F ? kNames[cmd - 0x40] : "unknown", args, pad_mode_name(p.mode, p.config), p.locked ? ", locked" : "");
}

void controller(int port, std::size_t at, std::uint32_t out_size) {
    const auto &in = bus.in;
    const auto &input = sample(port);
    if (!input.connected || in.empty() || in[0] != 0x01) {
        no_device();
        return;
    }
    Pad &p = bus.pads[port];
    const std::uint8_t cmd = in.size() > 1 ? in[1] : 0;
    auto put = [&](std::size_t i, std::uint8_t v) {
        if (i < out_size) bus.out[at + i] = v;
    };
    const auto reply = [&](std::array<std::uint8_t, 6> payload) {
        for (std::size_t i = 0; i < payload.size(); ++i) put(3 + i, payload[i]);
    };
    put(1, p.config ? kConfig : p.mode);
    put(2, 0x5A);
    const std::uint16_t raw = static_cast<std::uint16_t>(~input.buttons);
    auto data = [&]() {
        put(3, static_cast<std::uint8_t>(raw));
        put(4, static_cast<std::uint8_t>(raw >> 8));
        if (p.mode != kDigital)
            for (std::size_t i = 0; i < std::size(input.axes); ++i) put(5 + i, input.axes[i]);
        if (p.mode == kPressure)
            for (std::size_t i = 0; i < 12; ++i)
                put(9 + i, input.pressure(i));
    };
    switch (cmd) {
    case 0x40:
        reply({0, 0, 2, 0, 0, 0x5A});
        break;
    case 0x41:
        if (p.mode == kDigital) reply({});
        else reply({p.poll_mask[0], p.poll_mask[1], p.poll_mask[2], 0, 0, 0x5A});
        break;
    case 0x42: {
        data();
        std::uint8_t small = 0, large = 0;
        for (std::size_t i = 0; i < 6 && 3 + i < in.size(); ++i) {
            if (p.motors[i] == 0x00) small = in[3 + i] & 1u;
            if (p.motors[i] == 0x01) large = in[3 + i];
        }
        drive_motors(port, small != 0, large);
        break;
    }
    case 0x43:
        if (!p.config) data();
        else reply({});
        if (in.size() > 3) p.config = in[3] == 1;
        break;
    case 0x44:
        if (in.size() > 4) {
            p.mode = in[3] ? kAnalog : kDigital;
            p.locked = in[4] == 3;
        }
        reply({});
        break;
    case 0x45:
        reply({3, 2, p.mode != kDigital, 2, 1, 0});
        break;
    case 0x46:
        if (in.size() > 3 && in[3] == 0) reply({0, 0, 1, 2, 0, 0x0A});
        else reply({0, 0, 1, 1, 1, 0x14});
        break;
    case 0x47:
        reply({0, 0, 2, 0, 1, 0});
        break;
    case 0x4C:
        if (in.size() > 3 && in[3] == 0) reply({0, 0, 0, 4});
        else reply({0, 0, 0, 7});
        break;
    case 0x4D:
        for (std::size_t i = 0; i < 6 && 3 + i < in.size(); ++i) p.motors[i] = in[3 + i];
        drive_motors(port, false, 0);
        break;
    case 0x4F:
        if (in.size() > 5) std::copy_n(in.data() + 3, 3, p.poll_mask);
        p.mode = kPressure;
        reply({0, 0, 0, 0, 0, 0x5A});
        break;
    default:
        data();
        break;
    }
    if (pad_log()) log_pad_command(port, cmd, in, p);
}

std::uint8_t xor_of(const std::uint8_t *p, std::size_t n) {
    std::uint8_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v ^= p[i];
    return v;
}

// "<folder>/<name>.<tag><extension>" beside a card file: card.ps2 -> card.crash.ps2
std::string beside(const std::string &card, const char *tag) {
    const std::filesystem::path p = os::path(card);
    std::filesystem::path name = p.stem();
    name += std::string(".") + tag;
    name += p.extension();
    return os::utf8(p.parent_path() / name);
}

bool exists(const std::string &file) {
    std::error_code error;
    return std::filesystem::exists(os::path(file), error);
}


enum class CardFile { missing, empty, good, unusable, damaged };

// Reads a card file into `data` only when it is a whole card: 16384 pages of 512 bytes data + 16 bytes spare (ECC), 8650752 bytes,
// that passes card_problem; `why` says what is wrong otherwise. unusable: the file cannot be read at all (a folder, a file another
// program holds open). damaged: it was read, but is the wrong size (a raw image without the spare bytes, a bigger card, a file cut
// short) or its pages do not fit their ECC. empty: 0 bytes.
CardFile read_card_file(const std::string &file, std::vector<std::uint8_t> &data, std::string &why) {
    namespace fs = std::filesystem;
    const fs::path p = os::path(file);
    std::error_code error;
    const fs::file_status status = fs::status(p, error);
    if (status.type() == fs::file_type::not_found) return CardFile::missing;
    if (error) {
        why = "it cannot be looked at (" + error.message() + ")";
        return CardFile::unusable;
    }
    if (!fs::is_regular_file(status)) {
        why = "it is not a file (a folder card of another emulator?)";
        return CardFile::unusable;
    }
    const std::uintmax_t size = fs::file_size(p, error);
    if (error) {
        why = "its size cannot be read (" + error.message() + ")";
        return CardFile::unusable;
    }
    if (size == 0) return CardFile::empty;
    if (size != kCardBytes) {
        why = "it has " + std::to_string(size) + " bytes, a card file has " + std::to_string(kCardBytes) +
              (size == static_cast<std::uintmax_t>(512) * kPages ? " (a raw image without the spare ECC bytes?)" : "");
        return CardFile::damaged;
    }
    std::vector<std::uint8_t> got(kCardBytes);
    std::ifstream in(p, std::ios::binary);
    if (in) in.read(reinterpret_cast<char *>(got.data()), static_cast<std::streamsize>(kCardBytes));
    if (!in || in.gcount() != static_cast<std::streamsize>(kCardBytes)) {
        why = "it cannot be read (does another program have it open, or is it not allowed?)";
        return CardFile::unusable;
    }
    why = card_problem(got.data(), got.size());
    if (!why.empty()) return CardFile::damaged;
    data.swap(got);
    return CardFile::good;
}

// ---- backups ----

// Copy the previous contents before replacing the card for the first time
// on each run (so the card as it was when the game started is kept) and then at most every kBackupEvery while the game goes on
// saving. Only a file that passes card_problem is copied, a copy the same as the newest one is not made again, and the newest
// kKeepBackups are kept. A card file found damaged when a run starts is replaced by the newest good copy (load_card).
constexpr std::size_t kKeepBackups = 10;
constexpr std::chrono::minutes kBackupEvery{15};

std::filesystem::path backups_dir(const std::string &card) {
    const std::filesystem::path p = os::path(card);
    std::filesystem::path name = p.stem();
    name += ".backups";
    return p.parent_path() / name;
}

// the backups of a card, newest first (by the time the file was written, as quick saves: the clock goes back an hour once a year)
std::vector<std::filesystem::path> list_backups(const std::string &card) {
    namespace fs = std::filesystem;
    const std::string prefix = os::utf8(os::path(card).stem()) + "_";
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    std::error_code error;
    for (fs::directory_iterator it(backups_dir(card), error), end; !error && it != end; it.increment(error)) {
        const std::string name = os::utf8(it->path().filename());
        if (name.size() <= prefix.size() + 4 || name.compare(0, prefix.size(), prefix) != 0 || name.compare(name.size() - 4, 4, ".ps2") != 0) continue;
        std::error_code time_error;
        found.emplace_back(fs::last_write_time(it->path(), time_error), it->path());
    }
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first != b.first ? a.first > b.first : a.second > b.second; });
    std::vector<fs::path> paths;
    for (auto &entry : found) paths.push_back(std::move(entry.second));
    return paths;
}

// Copies the card file as it is now into its backups folder (see above). `must`: whatever the time since the last copy (the card
// about to be written fails the check, so the file there may be the last whole card). Called by the sole disk writer before the
// file is replaced. A false result means the existing card could not be inspected or preserved.
bool back_up(Card &c, bool must) {
#ifdef __EMSCRIPTEN__
    // Browser storage cannot hold backup images. Do not overwrite a good
    // image with a damaged revision without a durable backup.
    (void)c;
    return !must;
#else
    namespace fs = std::filesystem;
    const auto now = std::chrono::steady_clock::now();
    if (!must && c.backup_time && now - *c.backup_time < kBackupEvery) return true;
    std::vector<std::uint8_t> current;
    std::string why;
    const CardFile file = read_card_file(c.file, current, why);
    if (file != CardFile::good) return file != CardFile::unusable;
    const std::vector<fs::path> earlier = list_backups(c.file);
    if (!earlier.empty()) {
        std::vector<std::uint8_t> newest;
        if (read_card_file(os::utf8(earlier.front()), newest, why) == CardFile::good && newest == current) {
            c.backup_time = now;
            return true;
        }
    }
    const fs::path dir = backups_dir(c.file);
    std::error_code error;
    fs::create_directories(dir, error);
    const std::string base = os::utf8(os::path(c.file).stem()) + "_" + os::local_file_stamp();
    fs::path target = dir / os::path(base + ".ps2");
    for (int n = 2; fs::exists(target, error) && n < 100; ++n) target = dir / os::path(base + "_" + std::to_string(n) + ".ps2");
    if (!os::replace_file(os::utf8(target), current.data(), current.size(), &why)) {
        static bool complained = false;
        if (!complained) std::fprintf(stderr, "[mc] warning: no backup of the card was made: %s\n", why.c_str());
        complained = true;
        return false;
    }
    c.backup_time = now;
    std::fprintf(stderr, "[mc] backup of the card file before it is replaced: %s\n", os::utf8(target).c_str());
    const std::vector<fs::path> all = list_backups(c.file);
    for (std::size_t i = kKeepBackups; i < all.size(); ++i) fs::remove(all[i], error);
    return true;
#endif
}

// Keep the original name reachable until the restored card is atomically published.
// A second recovery within a second must not overwrite an earlier player's image.
// Prefer a second name for the existing file; FAT volumes need a durable copy instead.
std::string keep_damaged(const std::string &named, std::string &why) {
    namespace fs = std::filesystem;
    const fs::path source = os::path(named);
    const std::string stamp = "damaged-" + os::local_file_stamp();
    std::error_code ec;
    const bool plain_source = fs::is_regular_file(fs::symlink_status(source, ec));
    for (unsigned n = 1; n <= 100; ++n) {
        const std::string tag = n == 1 ? stamp : stamp + "_" + std::to_string(n);
        const std::string aside = beside(named, tag.c_str());
        const fs::path target = os::path(aside);
        const auto status = fs::symlink_status(target, ec);
        if (fs::exists(status)) {
            if (plain_source && fs::is_regular_file(status) && fs::equivalent(source, target, ec)) return aside;
            continue;
        }
        if (plain_source) {
            fs::create_hard_link(source, target, ec);
            if (!ec) return aside;
            if (ec == std::errc::file_exists) continue;
        }
        if (fs::copy_file(source, target, fs::copy_options::none, ec)) {
            std::FILE *f = os::open(aside, "rb+");
            if (f) {
#ifdef _WIN32
                const bool synced = _commit(_fileno(f)) == 0;
#else
                const bool synced = fsync(fileno(f)) == 0;
#endif
                if (std::fclose(f) == 0 && synced) return aside;
            }
            fs::remove(target, ec);  // only our own newly copied file
            why = "cannot sync the preserved card image";
            return {};
        }
        if (ec == std::errc::file_exists) continue;
        why = ec.message();
        return {};
    }
    why = "no free name for the damaged card";
    return {};
}

// With the card lock held, mount the newest verified backup after preserving any
// damaged original. A failed disk publication keeps the original live for a later retry.
bool restore_backup(const std::string &named, bool empty, std::vector<std::uint8_t> &data) {
    std::string why;
    for (const std::filesystem::path &backup : list_backups(named)) {
        std::vector<std::uint8_t> got;
        if (read_card_file(os::utf8(backup), got, why) != CardFile::good) {
            std::fprintf(stderr, "[mc] the backup %s is damaged too (%s); trying an older one\n", os::utf8(backup).c_str(), why.c_str());
            continue;
        }
        if (!empty) {
            const std::string aside = keep_damaged(named, why);
            if (aside.empty()) {
                std::fprintf(stderr, "[mc]          It cannot be preserved (%s), so it is not replaced by a backup.\n", why.c_str());
                return false;
            }
            std::fprintf(stderr, "[mc]          The damaged file is kept as %s.\n", aside.c_str());
        }
        if (!os::replace_file(named, got.data(), got.size(), &why))
            std::fprintf(stderr, "[mc] warning: the backup cannot be copied to %s (%s); it is used from memory and written there on the next save\n",
                         named.c_str(), why.c_str());
        std::fprintf(stderr, "[mc]          The card was restored from the backup %s.\n", os::utf8(backup).c_str());
        data.swap(got);
        return true;
    }
    return false;
}

// Even a dangling recovery link or unreadable directory is evidence against a clean install. Leave all such files to the
// existing recovery workflow. Our own abandoned staging names can be ignored, but are never reused or removed on startup.
bool no_card_history(const std::filesystem::path &card) {
    namespace fs = std::filesystem;
    std::error_code error;
    for (fs::directory_iterator it(card.parent_path(), error), end; !error && it != end; it.increment(error)) {
        std::string name = os::utf8(it->path().filename());
#ifdef _WIN32
        for (char &c : name) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
#endif
        if (name.starts_with("card.") && name != "card.ps2.lock" && !name.starts_with("card.ps2.pc-init-")) return false;
    }
    return !error;
}

void load_card() {
    Card &c = g_card;
    std::lock_guard hold(c.lock);
    const auto &named = g_options.memcard_path;
    if (c.present || c.looked || named.empty()) return;
    c.looked = true;

    const auto &profile = g_options.user_data_dir;
    const auto target = os::path(named);
    const bool is_default = !profile.empty() && target.is_absolute() &&
                            target == os::path(profile) / "card.ps2";
    if (is_default && (!os::path_without_links(target) || !os::path_without_links(os::path(named + ".lock")))) {
        std::fprintf(stderr, "[mc] default card or lock path cannot be used safely; no card is mounted: %s\n", named.c_str());
        return;
    }
    bool busy = false;
    std::string why;
    if (!c.owner.take(named + ".lock", busy, why, is_default)) {
        std::fprintf(stderr, "[mc] cannot lock %s (%s); no card is mounted\n", named.c_str(),
                     busy ? "already in use" : why.c_str());
        return;
    }
    // A previous recovery file may contain independent progress. Never
    // redirect writes to it when the requested image fails admission.
    const auto fresh = beside(named, "fresh");
    if (exists(fresh))
        std::fprintf(stderr, "[mc] note: %s holds saves separate from %s.\n", fresh.c_str(), named.c_str());

    std::vector<std::uint8_t> data;
    auto status = read_card_file(named, data, why);
    if (status == CardFile::unusable) {
        std::fprintf(stderr, "[mc] cannot read %s (%s); no card is mounted\n", named.c_str(), why.c_str());
        return;
    }
    const bool lost = status == CardFile::empty && !list_backups(named).empty();
    if (status == CardFile::damaged || lost) {
        if (!restore_backup(named, lost, data)) {
            std::fprintf(stderr, "[mc] damaged card %s (%s) could not be restored; no card is mounted\n",
                         named.c_str(), lost ? "empty file" : why.c_str());
            return;
        }
        status = CardFile::good;
    }
    if (is_default && status == CardFile::missing) {
        if (!os::path_without_links(target) || !no_card_history(target)) {
            std::fprintf(stderr, "[mc] default card is missing, but its path or neighboring card files need attention; no card is created: %s\n", named.c_str());
            return;
        }
        data = card::formatted_card();
        if (!os::create_file_once(target, data.data(), data.size(), why)) {
            std::fprintf(stderr, "[mc] cannot safely create the default card; no card is mounted: %s (%s)\n", named.c_str(), why.c_str());
            return;
        }
        status = CardFile::good;
        std::fprintf(stderr, "[mc] created an empty formatted card: %s\n", named.c_str());
    }
    c.file = named;
    c.crash_file = beside(c.file, "crash");
    if (exists(c.crash_file))
        std::fprintf(stderr, "[mc] note: %s holds the card as it was when the program crashed on an earlier run; %s is the last card written normally.\n",
                     c.crash_file.c_str(), c.file.c_str());
    const bool blank = status == CardFile::missing || status == CardFile::empty;
    if (blank) data.assign(kCardBytes, 0xff);
    c.data = card::Image(std::move(data), true);
    c.present = true;
    std::fprintf(stderr, "[mc] card in slot 1: %s%s\n", c.file.c_str(), blank ? " (new, unformatted)" : "");
}

void memory_card(std::size_t at, std::uint32_t out_size) {
    Card &c = g_card;
    std::lock_guard<std::mutex> hold(c.lock);
    const auto &in = bus.in;
    if (!c.present || in.size() < 2 || in[0] != 0x81) {
        no_device();
        return;
    }
    const std::size_t n = out_size;
    auto put = [&](std::size_t i, std::uint8_t v) {
        if (i < n) bus.out[at + i] = v;
    };
    auto ack = [&] {
        for (std::size_t i = 2; i + 2 < n; ++i) put(i, 0x00);
        if (n >= 2) put(n - 2, 0x2B);
        if (n >= 1) put(n - 1, c.term);
    };
    const std::uint8_t cmd = in[1];
    static const bool trace = std::getenv("PS2_TRACE_MC") != nullptr;
    if (trace) std::fprintf(stderr, "[mc] cmd %02X in %zu out %zu page %zu packet %u\n", cmd, in.size(), n, c.address / kPageBytes, bus.index);
    switch (cmd) {
    case 0x21: case 0x22: case 0x23: {
        const std::uint32_t page = in.size() > 5 ? static_cast<std::uint32_t>(in[2] | (in[3] << 8) | (in[4] << 16) | (in[5] << 24)) : 0u;
        c.address = static_cast<std::size_t>(std::min(page, kPages - 1)) * kPageBytes;
        if (trace) std::fprintf(stderr, "[mc] %s page %u (frame %llu)\n", cmd == 0x21 ? "erase" : cmd == 0x22 ? "write" : "read", page, static_cast<unsigned long long>(ps2::frames_run()));
        if (cmd == 0x22) ++c.writes;
        if (cmd == 0x23) ++c.reads;
        ack();
        break;
    }
    case 0x26: {
        const std::uint8_t spec[8] = {0x00, 0x02, kBlockPages, 0x00, 0x00, 0x40, 0x00, 0x00};
        put(2, 0x2B);
        for (std::size_t i = 0; i < 8; ++i) put(3 + i, spec[i]);
        put(11, xor_of(spec, 8));
        put(12, c.term);
        break;
    }
    case 0x27: {
        // 81 27 <new terminator> 00 00 -> the answer ends with the OLD terminator (public documentation: ps2tek, "SIO2 PS2 Memcards";
        // mcman asks again until it sees the new one, which is why either way works for it)
        ack();
        if (in.size() > 2) c.term = in[2];
        break;
    }
    case 0x28:
        put(2, 0x2B);
        put(3, c.term);
        put(4, 0x55);
        break;
    case 0x42: {
        const std::size_t len = in.size() > 2 ? in[2] : 0;
        if (in.size()>3 && c.address<kCardBytes) {
            const auto size=std::min({len,in.size()-3,kCardBytes-c.address});
            if (size) {
                const auto first=std::min(size,card::Image::block_bytes-c.address%card::Image::block_bytes);
                auto *begin=c.data.edit_page(c.address/kPageBytes)+c.address%kPageBytes;
                // Packets contain up to 255 bytes and can cross one block boundary.
                // Detach both parts before changing either one.
                if (first<size) {
                    auto *next=c.data.edit_page((c.address+first)/kPageBytes);
                    std::copy_n(in.data()+3+first,size-first,next);
                }
                std::copy_n(in.data()+3,first,begin);
                for (auto page=c.address/kPageBytes;page<=(c.address+size-1)/kPageBytes;++page)
                    c.data.page_ecc_verified(page,false);
                c.address+=size;
            }
        }
        c.changed();
        // the answer is 2B, the terminator, the filler, and the terminator again as the last byte (ps2tek; mcman only looks at the last)
        ack();
        put(n - 2, 0x00);
        put(2, 0x2B);
        put(3, c.term);
        break;
    }
    case 0x43: {
        const std::size_t len = in.size() > 2 ? in[2] : 0;
        std::uint8_t sum = 0;
        put(2, 0x2B);
        put(3, c.term);
        for (std::size_t i = 0; i < len; ++i) {
            const auto address=c.address;
            const std::uint8_t v=address<kCardBytes ? c.data.page(address/kPageBytes)[address%kPageBytes] : 0xff;
            if (address<kCardBytes) ++c.address;
            sum ^= v;
            put(4 + i, v);
        }
        put(4 + len, sum);
        put(5 + len, c.term);
        break;
    }
    case 0x82: {
        if (c.address<kCardBytes) c.data.erase_block(c.address/card::Image::block_bytes);
        ++c.erases;
        c.changed();
        ack();
        break;
    }
    default:
        ack();
        break;
    }
}

void process() {
    const std::uint32_t reg = bus.config[bus.index % kDescriptors];
    const std::uint32_t in_size = (reg >> 8) & 0x1FFu, out_size = (reg >> 18) & 0x1FFu;
    if (bus.in.size() < in_size) return;
    const int port = static_cast<int>(reg & 3u);
    const std::size_t at = bus.out.size();
    bus.out.resize(at + out_size, 0xFF);
    if (bus.index == 0) bus.stat = 0x1100u;
    const std::uint32_t device = bus.config[kDescriptors + port * 2 + 1];
    if (port == 2) memory_card(at, out_size);
    else if (device == 0x5FFFFu || device == 0x00030064u || port >= 2) no_device();
    else controller(port, at, out_size);
    bus.in.clear();
    ++bus.index;
}

void run_transfer() {
    Dma &in = bus.dma[0], &out = bus.dma[1];
    if (in.armed) {
        // Each DMA starts at the first SEND3 entry. Consecutive mcman transfers can omit the
        // control reset, so carrying the previous index would select the wrong commands and packet sizes.
        bus.index = 0;
        bus.in.clear();
        for (std::uint32_t b = 0; b < in.blocks; ++b) {
            for (std::uint32_t i = 0; i < in.block_bytes; ++i) bus.in.push_back(read8(in.madr + b * in.block_bytes + i));
            process();
        }
        in.armed = false;
        hw::dma_done(11);
    }
    if (out.armed) {
        for (std::uint32_t b = 0; b < out.blocks && b < kDescriptors; ++b) {
            const std::uint32_t size = (bus.config[b] >> 18) & 0x1FFu;
            for (std::uint32_t i = 0; i < size && !bus.out.empty(); ++i) {
                write8(out.madr + b * out.block_bytes + i, bus.out.front());
                bus.out.pop_front();
            }
        }
        out.armed = false;
        hw::dma_done(12);
    }
    hw::raise_interrupt(17);
}

}

void soft_reset() {
    // Reboot discards the IOP's transport state. Devices stay connected.
    bus.config.fill(0);
    bus.index = 0;
    bus.stat = 0;
    bus.in.clear();
    bus.out.clear();
    bus.dma[0] = bus.dma[1] = Dma{};
}

void reset() {
    soft_reset();
    bus.pads[0] = Pad{};
    bus.pads[1] = Pad{};
    stop_motors();
    // Reset transport registers, not the mounted image, writer or file lock.
    {
        const std::lock_guard hold(g_card.lock);
        g_card.address = 0;
        g_card.term = 0x55;
    }
    load_card();
}

namespace {

// Writes the card to its file so that the file is always a whole card, the old one or the new one: the bytes go to
// "<file>.tmp", are forced to the disk, and the finished file then replaces the old one in one step (os::replace_file). A crash,
// a kill, a power cut or a full disk in the middle leaves the old card where it was (and a stray .tmp file that the next write
// overwrites). Before that, a copy of the file there goes to the card's backups folder (back_up). A card that fails the check (the
// run ends while the game is in the middle of a save, or something went wrong) is still written, since it is what the game has,
// but only after the file it replaces was copied, whatever the time since the last copy: so a whole card is never replaced by a
// broken one without a copy, and the next run finds the file damaged and goes back to that copy.
bool replace_card_image(const std::string &path,const card::Image &image) {
    return os::replace_file_from(path,[](std::FILE *file,const void *source) noexcept {
        return static_cast<const card::Image *>(source)->visit_regions([&](std::span<const std::uint8_t> bytes) {
            return std::fwrite(bytes.data(),1,bytes.size(),file)==bytes.size();
        });
    },&image);
}

bool write_card_file(Card &c,const card::Image &image,bool hurry) {
    const std::string problem=card_problem(image);
    static bool said = false;
    if (!problem.empty() && !said) std::fprintf(stderr, "[mc] warning: the card the game has now fails the check (%s); the card file is copied before it is replaced\n", problem.c_str());
    said = said || !problem.empty();
    const bool must_preserve = !problem.empty();
    if (!hurry || must_preserve) {
        const bool preserved = back_up(c, must_preserve);
        if (must_preserve && !preserved) return false;
    }
    return replace_card_image(c.file,image);
}

// The only disk writer. New mutations can proceed while this revision is
// checked, backed up and atomically published. Never mark later changes clean.
bool publish_card(Card &c,card::Image image,std::uint64_t revision,bool hurry) noexcept {
    bool saved=false;
    try {
        saved=write_card_file(c,image,hurry);
    } catch(const std::exception &error) {
        std::fprintf(stderr,"[mc] card write failed: %s\n",error.what());
    } catch(...) {
        std::fprintf(stderr,"[mc] card write failed\n");
    }
    {
        std::lock_guard hold(c.lock);
        c.write_failed.store(!saved,std::memory_order_release);
        if(saved && c.revision==revision)c.dirty=false;
        if(!saved)c.quiet=0;
    }
    if(saved) {
        std::fprintf(stderr,"[mc] card file written: %s\n",c.file.c_str());
        ++c.saved_notices;
    } else {
        static bool complained=false;
        if(!complained)std::fprintf(stderr,"[mc] cannot write %s (the card stays in memory and is tried again)\n",c.file.c_str());
        complained=true;
    }
    return saved;
}

using CardClock=std::chrono::steady_clock;
using Deadline=CardClock::time_point;
Deadline close_deadline() { return CardClock::now()+std::chrono::milliseconds(500); }

bool acquire_card_lock(std::unique_lock<std::mutex> &lock,bool wait,Deadline deadline) {
    if(!wait)return lock.try_lock();
    if(deadline==Deadline::max()) {lock.lock();return true;}
    while(CardClock::now()<deadline) {
        if(lock.try_lock())return true;
        std::this_thread::sleep_until(std::min(deadline,CardClock::now()+std::chrono::milliseconds(5)));
    }
    return false;
}

bool write_ready(const CardWriteReceipt &write,bool wait,Deadline deadline) {
    if(!wait)return write.wait_for(std::chrono::seconds(0))==std::future_status::ready;
    if(deadline!=Deadline::max())return write.wait_until(deadline)==std::future_status::ready;
    write.wait();return true;
}

CardPersistence persist_card(CardWriteReceipt &receipt,bool wait,Deadline deadline=Deadline::max()) {
    auto &c=g_card;
    const bool hurry=deadline!=Deadline::max();
    for(;;) {
        if(receipt.valid()) {
            if(!write_ready(receipt,wait,deadline))return CardPersistence::pending;
            return receipt.get()?CardPersistence::saved:CardPersistence::failed;
        }
        CardWriteReceipt earlier;
        {
            std::unique_lock hold(c.lock,std::defer_lock);
            if(!acquire_card_lock(hold,wait,deadline))return CardPersistence::pending;
            if(!c.present || c.file.empty()) {
                c.write_failed.store(true,std::memory_order_release);
                return CardPersistence::failed;
            }
            if(c.writer.valid() && !write_ready(c.writer,false,deadline)) {
                if(c.writer_revision==c.revision)receipt=c.writer;
                else earlier=c.writer;
            } else if(!c.dirty) {
                return CardPersistence::saved;
            } else {
                // Capture only under the image lock; no ECC, backup or
                // filesystem operations run in the EE/VBlank owner.
                try {
                    auto image=c.data;
                    const auto revision=c.revision;
                    c.writer_revision=revision;
                    c.writer=std::async(std::launch::async,[image=std::move(image),revision,hurry]() mutable {
                        return publish_card(g_card,std::move(image),revision,hurry);
                    }).share();
                    receipt=c.writer;
                    c.quiet=0;
                } catch(...) {
                    c.quiet=0;
                    c.write_failed.store(true,std::memory_order_release);
                    std::fprintf(stderr,"[mc] unable to queue card write\n");
                    return CardPersistence::failed;
                }
            }
        }
        // Never start a second publication over an older in-flight image.
        // Wait only on an explicit blocking request or final shutdown.
        if(earlier.valid() && !write_ready(earlier,wait,deadline))return CardPersistence::pending;
    }
}

// Notify on the caller's thread, not from filesystem work.
void deliver_card_notices() {
    const auto saved=g_card.saved_notices.exchange(0);
    if(g_options.on_memcard_saved)for(unsigned i=0;i<saved;++i)g_options.on_memcard_saved();
}

}

CardPersistence poll_card_persistence(CardWriteReceipt &receipt,bool wait) {
    const auto status=persist_card(receipt,wait);
    deliver_card_notices();
    return status;
}

// Low-level card packets retain the quiet-frame policy. VBlank only queues
// the image and never waits on the filesystem.
void flush_cards() {
    deliver_card_notices();
    Card &c=g_card;
    if(!c.dirty || c.quiet.fetch_add(1)+1<50)return;
    CardWriteReceipt receipt;
    (void)persist_card(receipt,false);
}

// Normal shutdown joins the current publication and persists later changes.
// One console-close deadline covers both lock contention and all revisions.
bool flush_cards_now(bool hurry) {
    Card &c = g_card;
    const auto deadline=hurry ? close_deadline() : Deadline::max();
    bool saved=true;
    // Even if the worker has just cleared dirty, join its completion before
    // delivering the final notice or releasing the mounted card.
    if(c.present) do {
        CardWriteReceipt receipt;
        const auto status=persist_card(receipt,true,deadline);
        if(status!=CardPersistence::saved) {
            saved=false;
            if(status==CardPersistence::pending)
                std::fprintf(stderr,"[mc] card writer is busy; keeping the last whole card\n");
            break;
        }
    } while(c.dirty);
    if(hurry)return saved && !c.dirty.load(std::memory_order_acquire);
    deliver_card_notices();
    std::lock_guard hold(c.lock);
    const std::uint64_t used = c.reads + c.writes + c.erases;
    if (used != c.reported) {  // what the game did with the card, so a log tells at a glance whether it ever saved
        c.reported = used;
        std::fprintf(stderr, "[mc] card use so far: %llu page reads, %llu page writes, %llu block erases\n", static_cast<unsigned long long>(c.reads),
                     static_cast<unsigned long long>(c.writes), static_cast<unsigned long long>(c.erases));
    }
    const auto files = c.file_reads + c.file_changes;
    if (files != c.file_reported) {
        c.file_reported = files;
        std::fprintf(stderr, "[mc] native card use so far: %llu file reads, %llu file changes\n",
                     static_cast<unsigned long long>(c.file_reads), static_cast<unsigned long long>(c.file_changes));
    }
    return saved && !c.dirty.load(std::memory_order_acquire);
}

bool card_write_failed() noexcept { return g_card.write_failed.load(std::memory_order_acquire); }

// After a crash. The card file is written 50 frames (under a second) after the game's last card write, so a card that changed
// since then may be half of a save, or damaged along with the rest of the program's memory: it never goes over the card file,
// which keeps the last whole card. It goes to "<name>.crash.ps2" beside it instead, which a player can try (copy it over the
// card file) if the newest save is missing. The card lock is waited for only a moment (the crashed thread may hold it, in the
// middle of a page), and nothing is written without it. Nothing is printed here (the crashed thread may hold the lock of stderr):
// returns 0 when the card had not changed, 1 when the copy was written (`where` is its name), 2 when the card was busy, 3 when
// the copy could not be written.
int save_card_after_crash(const char **where) {
    Card &c = g_card;
    if (!c.present || !c.dirty || c.crash_file.empty()) return 0;
    std::unique_lock<std::mutex> hold(c.lock, std::defer_lock);
    if (!acquire_card_lock(hold, true, close_deadline())) return 2;
    if (!replace_card_image(c.crash_file,c.data)) return 3;
    if (where) *where = c.crash_file.c_str();
    return 1;
}

bool card_differs(std::span<const std::uint8_t> saved) {
    const std::lock_guard hold(g_card.lock);
    if (!g_card.present) return false;
    if (saved.size()!=kCardBytes) return true;
    return !g_card.data.visit_regions([&](std::span<const std::uint8_t> bytes) {
        const bool same=std::ranges::equal(bytes,saved.first(bytes.size()));
        saved=saved.subspan(bytes.size());
        return same;
    });
}

// A copy of the card as the game sees it now: the file is written 50 frames after a change, so it can be behind. With wait false the
// card is given up after a moment when a card command holds it (the report of a hanging game must not hang too).
bool card_image(std::vector<std::uint8_t> &out, bool wait) {
    Card &c = g_card;
    if (!c.present) return false;
    std::unique_lock<std::mutex> hold(c.lock, std::defer_lock);
    if (wait) hold.lock();
    else
        for (int i = 0; i < 40 && !hold.try_lock(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!hold.owns_lock()) return false;
    const auto snapshot=c.data;
    hold.unlock();
    out.resize(kCardBytes);
    auto position=out.begin();
    snapshot.visit_regions([&](std::span<const std::uint8_t> bytes) {
        position=std::copy(bytes.begin(),bytes.end(),position);
        return true;
    });
    return true;
}

namespace {

card::Timestamp card_timestamp() {
    const auto now = static_cast<std::time_t>(rtc_seconds() + 9 * 3600);
    std::tm date{};
#ifdef _WIN32
    gmtime_s(&date, &now);
#else
    gmtime_r(&now, &date);
#endif
    const unsigned year = date.tm_year + 1900;
    return {0, static_cast<std::uint8_t>(date.tm_sec), static_cast<std::uint8_t>(date.tm_min),
            static_cast<std::uint8_t>(date.tm_hour), static_cast<std::uint8_t>(date.tm_mday),
            static_cast<std::uint8_t>(date.tm_mon + 1), static_cast<std::uint8_t>(year),
            static_cast<std::uint8_t>(year >> 8)};
}

void card_changed(card::Status status) {
    if (status != card::Status::ok) return;
    ++g_card.file_changes;
    g_card.changed();
}

}

card::Result card_capacity() {
    std::lock_guard hold(g_card.lock);
    return card::free_clusters(g_card.data);
}

card::Result list_card_files(std::string_view pattern, std::size_t skip, std::span<card::Entry> entries) {
    std::lock_guard hold(g_card.lock);
    return card::list(g_card.data, pattern, skip, entries);
}

card::Result count_card_files(std::string_view pattern, std::size_t skip) {
    std::lock_guard hold(g_card.lock);
    return card::list(g_card.data, pattern, skip);
}

card::Status stat_card_file(std::string_view path, card::Entry &entry) {
    std::lock_guard hold(g_card.lock);
    return card::stat(g_card.data, path, entry);
}

card::Result read_card_data(std::string_view path, std::size_t offset, std::span<std::uint8_t> destination) {
    std::lock_guard hold(g_card.lock);
    const auto result = card::read(g_card.data, path, offset, destination);
    if (result.status == card::Status::ok) ++g_card.file_reads;
    return result;
}

card::Result write_card_data(std::string_view path, std::size_t offset, std::span<const std::uint8_t> source) {
    std::lock_guard hold(g_card.lock);
    const auto result = card::write(g_card.data, path, offset, source, card_timestamp());
    card_changed(result.status);
    return result;
}

static card::Status edit_card(auto change) {
    std::lock_guard hold(g_card.lock);
    const auto status = change(g_card.data);
    card_changed(status);
    return status;
}

card::Status create_card_file(std::string_view path) {
    return edit_card([&](auto &image) { return card::create(image, path, card::EntryKind::file, card_timestamp()); });
}

card::Status create_card_directory(std::string_view path) {
    return edit_card([&](auto &image) { return card::create(image, path, card::EntryKind::directory, card_timestamp()); });
}

card::Status set_card_directory_mode(std::string_view path, std::uint16_t mode) {
    return edit_card([&](auto &image) { return card::set_directory_mode(image, path, mode); });
}

card::Status delete_card_entry(std::string_view path) {
    return edit_card([&](auto &image) { return card::erase(image, path, card_timestamp()); });
}

card::Status format_card(bool formatted) {
    std::lock_guard hold(g_card.lock);
    if (!g_card.present) return card::Status::absent;
    g_card.data=card::Image(formatted ? card::formatted_card() : std::vector<std::uint8_t>(kCardBytes,0xff),true);
    card_changed(card::Status::ok);
    return card::Status::ok;
}

std::uint32_t read(std::uint32_t a) {
    const auto index = (a - kConfigBase) / 4;
    if (index < bus.config.size()) return bus.config[index];
    switch (a) {
    case 0x1F808264u: {
        if (bus.out.empty()) return 0xFF;
        const std::uint8_t v = bus.out.front();
        bus.out.pop_front();
        return v;
    }
    case 0x1F80826Cu: return bus.stat;
    case 0x1F808270u: return 0xF;
    default: return 0;
    }
}

void write(std::uint32_t a, std::uint32_t v) {
    const auto index = (a - kConfigBase) / 4;
    if (index < bus.config.size()) {
        bus.config[index] = v;
        return;
    }
    switch (a) {
    case 0x1F808260u:
        bus.in.push_back(static_cast<std::uint8_t>(v));
        process();
        break;
    case 0x1F808268u:
        if ((v & 0xCu) == 0xCu) {
            bus.index = 0;
            bus.in.clear();
            bus.out.clear();
        }
        if (v & 1u) run_transfer();
        break;
    default:
        break;
    }
}

void arm_dma(int channel, std::uint32_t madr, std::uint32_t block_words, std::uint32_t blocks) {
    bus.dma[channel == 11 ? 0 : 1] = {true, madr, block_words * 4, blocks};
}

void disarm_dma(int channel) {
    bus.dma[channel == 11 ? 0 : 1] = {};
}

void state(ps2::state::Stream &s) {
    s.tag("sio2");
    bus.state(s);
    {
        const std::lock_guard hold(g_card.lock);
        s.size(g_card.address);
        s.pod(g_card.term);
        if (g_card.address > kCardBytes) throw std::runtime_error("invalid SIO2 card address");
    }
    // A save can fall after VBlank but before the game reads either port.
    // Resume that tick, without pulling future input or rumble from the host.
    auto latched = ports;
    for (auto &pad : latched)
        s.fields(pad.buttons, pad.axes, pad.l2, pad.r2, pad.cross, pad.square, pad.connected);
    if (s.loading()) {
        ports = latched;
        stop_motors();
    }
}

}

namespace ps2 {

// Writes the memory card file if the game changed the card since it was last written. The host calls this wherever the game can end
// (after the emulation returns, when the window is closed, on Ctrl+C or a crash with hurry set) so that a save is never lost.
bool flush_memory_card(bool hurry) { return iop::sio2::flush_cards_now(hurry); }
bool memory_card_write_failed() noexcept { return iop::sio2::card_write_failed(); }

bool memory_card_image(std::vector<std::uint8_t> &out, bool wait) { return iop::sio2::card_image(out, wait); }

// The crash path of the host (host/main.cpp declares it; see save_card_after_crash above for what it does and returns).
int save_memory_card_after_crash(const char **where) { return iop::sio2::save_card_after_crash(where); }

}
