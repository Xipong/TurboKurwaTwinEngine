// Installed roots can be included after the guest entry in generated.hpp.
#include <cstdint>
namespace ps2 { struct Cpu; void syscall(Cpu &, std::uint32_t); }

#include "ps2/afs.hpp"
#include "ps2/audio_clip_work.hpp"
#include "ps2/installed_catalog.hpp"
#include "ps2/installed_components.hpp"
#include "ps2/optical_disc.hpp"
#include "ps2/replay_cache.hpp"
#include "ps2/retained_bank.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace ps2::disc {
// Synthetic optical backend. The bound IOMAN file keeps the LBA, not a cursor.
std::optional<Entry> find(const std::string &name) {
    if (name.empty()) return {};
    return Entry{0x300000, 32, name == "directory"};
}
void read_bytes(std::uint64_t offset, void *out, std::size_t n) {
    if (offset != 0x180000003ull || n != 1) throw std::runtime_error("optical byte position");
    *static_cast<char *>(out) = 'x';
}
} // namespace ps2::disc

namespace {
using namespace ps2::installed_file;
namespace work = ps2::audio::source_work;
using Bytes = std::vector<std::uint8_t>;

void require(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}
void rejects(auto operation) {
    try { operation(); } catch (const std::runtime_error &) { return; }
    throw std::runtime_error("invalid request accepted");
}

void optical() {
    ps2::disc::OpticalFile file;
    std::uint32_t size{};
    require(!file.bind("", size) && !file.bind("directory", size), "non-file bound");
    require(file.bind("data", size) && size == 32, "optical size");
    char byte{};
    file.read(3, &byte, 1);
    require(byte == 'x', "optical source");
}

void components() {
    const std::string hash(64, 'b');
    const auto row = [&](auto start, auto size, const char *name) {
        return std::to_string(start) + "\t" + std::to_string(size) + "\t" + hash + "\t" + name + "\n";
    };
    const auto head = "EXTENTS\n16\t" + hash + "\n";
    const auto parse = [](std::string_view text) { return parse_layout(text, "EXTENTS", 4, {16, 5, 16, 2}); };
    for (const auto *name : {"A/b", "a/B", "a", "../b", "b/NUL.bin", "b//x", "/x", "x."})
        rejects([&] { parse(head + row(0, 4, "a/b") + row(4, 12, name)); });
    rejects([&] { parse(head + row(0, 4, "a") + row(5, 11, "b")); });
    rejects([&] { parse(head + row(0, 15, "a")); });
    rejects([&] { parse(head + row(0, 16, "a") + "\r"); });
#if defined(_WIN32) || defined(__linux__)
    const auto manifest = head + row(0, 3, "z") + row(3, 1, "pad") + row(4, 4, "a") +
                          row(8, 4, "split") + row(12, 4, "b");
    const auto rows = parse(manifest);
    using Files = Components<4>;
    std::atomic<int> ordinary{};
    auto files = std::make_shared<Files>(Files::admit(rows, 3,
        [](const Extent &e) { return e.name == "pad"; }, [](const Extent &e) { return e.name == "split"; },
        [&](const Extent &e, Component &file, std::string_view padding) {
            if (e.name == "split") {
                require(ordinary == 2, "special admission was not a barrier");
                return;
            }
            ++ordinary;
            if (e.name == "z") {
                require(padding == "pad" && file.last_sector.size() == 1, "wrong tail geometry");
                file.last_sector[0] = '!';
            }
            file.snapshot = std::make_shared<const Bytes>(e.size, e.name.front());
        }, [](auto name) { return "guest/" + name; }));
    require(files->size() == 3 && files->find("guest/a") == 1 && files->find("guest/z") == 0 &&
            !files->find("guest/split") && (*files)[2].declared_sha256.back() == 0xbb, "ordinal index");
    require(!files->prepare_sectors(files, 0, 2) && !files->prepare_sectors(files, 2, 1) &&
            !files->prepare_sectors(files, 1, 0), "crossed component boundary");
    auto read = files->prepare_sectors(files, 0, 1);
    files.reset();
    char out[4]{};
    read(out);
    require(std::string_view(out, 4) == "zzz!", "retained exact sector");
    rejects([&] { read(nullptr); });
#endif
}

#if defined(_WIN32) || defined(__linux__)
struct Fixture {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("asset-transport-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() { require(std::filesystem::create_directory(path), "temporary directory"); }
    ~Fixture() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};

void catalog() {
    Fixture fixture;
    std::filesystem::create_directory(fixture.path / "sub");
    const auto path = fixture.path / "sub/data";
    std::ofstream(path, std::ios::binary) << "abcd";
    PinnedRoot root(fixture.path);
    rejects([&] { root.file("../absent"); });
    bool directory = false;
    PinnedRoot::Admission admission{1};
    auto parent = root.file("sub", &directory, &admission);
    require(directory && file_size(open_child(root, "sub", parent, "data", admission)) == 4, "pinned child");
    rejects([&] { open_child(root, "sub", parent, "../escape", admission); });
    CatalogRoot source(fixture.path, 2);
    using Bank = Catalog<Handle, 2>;
    Bank bank(std::make_shared<const std::string>("sub/data"),
              [](const auto &name, auto) { return CatalogEntry{name.c_str(), 4}; },
              source, inspect, read_file, 2, 8, [source](const char *name) { return source.prepare(name); });
    require(bank.find("sub/data").value().ordinal == 0 && !bank.find("SUB/data"), "first ordinal wins");
    char out{};
    bank.read_member(1, 2, &out, 1);
    require(out == 'c', "positioned range");
    bank.read_member(1, 4, nullptr, 0);
    rejects([&] { bank.read_member(0, 4, &out, 1); });
    rejects([&] { bank.acquire(1, 5); });
    auto lease = bank.acquire(0, 4);
    require(lease == bank.acquire(0, 4) && bank.stats().hits == 1, "resident lease not reused");
    std::ofstream(path, std::ios::binary | std::ios::app) << "5";
    rejects([&] { bank.acquire(0, 4); });
    require(lease->at(2) == 'c' && bank.stats().validation_failures == 1, "stale source published");
}
#endif

void split_files() {
    Bytes rows{2,0,0,0,'a','.','x',0, 3,0,0,0,'b','.','x',0};
    const auto bank = [&] {
        return RetainedBank<Bytes, 2, 4>("index", ".x", [&](std::string_view name) {
            if (name == "index") return rows;
            if (name == "a.x") return Bytes{1,2};
            return Bytes{3,4,5};
        }, [](const Bytes &bytes) { return bytes.size(); },
        [](const Bytes &bytes, std::uint64_t at, char *out, std::size_t n) {
            std::memcpy(out, bytes.data() + at, n);
        });
    };
    const auto retained = bank();
    rows[12] = 'A';
    rejects(bank); // case collision, even with a case-sensitive opener
    rows[12] = 'b';
    rows[15] = 'y';
    rejects(bank); // name lacks terminator
    rows[15] = 0;
    rows[8] = 2;
    rejects(bank); // mismatched member size
    char out{};
    retained.read_member(1, 2, &out, 1);
    require(out == 5 && !retained.member_size(2), "split ordinal");
    retained.read_member(0, 2, nullptr, 0);
    rejects([&] { retained.read_member(1, 3, &out, 1); });
}

struct Source {
    std::uint64_t mount{}, size{};
    std::function<void(std::uint64_t, void *, std::size_t)> read;
};
std::atomic<unsigned> decodes{};
unsigned decode(std::span<const std::uint8_t> input, std::vector<std::int16_t> &out) {
    ++decodes;
    out.assign(input.begin(), input.end());
    return 8000;
}

void audio() {
    Bytes raw{'A','F','S',0, 2,0,0,0, 24,0,0,0, 4,0,0,0, 32,0,0,0, 5,0,0,0,
              1,2,3,4,0,0,0,0,5,6,7,8,9};
    Source source{7, raw.size(), [&](auto offset, auto out, auto n) {
        require(offset <= raw.size() && n <= raw.size() - offset, "read outside archive");
        std::memcpy(out, raw.data() + offset, n);
    }};
    using Archive = ps2::afs::Archive<Source>;
    const auto open = [&] { return Archive::open(source, {2, 8, 4, 8}); };
    auto archive = open();
    require(archive.size() == 2 && !archive.member(2).read, "AFS directory");
    const auto first = archive.member(0), second = archive.member(1);
    archive = {};
    raw[16] = 24;
    require(!open().size(), "AFS overlap");
    raw[16] = 31;
    require(!open().size(), "AFS misalignment");
    raw[16] = 32; raw[20] = 6;
    require(!open().size(), "AFS truncated member");
    char byte{};
    rejects([&] { first.read(4, &byte, 1); });
    work::PrefixScan<Source, 2, 3> scan(7, [&](auto index) { return index ? second : first; });
    scan.read();
    auto other = first;
    ++other.mount;
    require(scan.find(0, first).size() == 3 && scan.find(1, second)[2] == 7 &&
            scan.find(0, other).empty() && scan.find(1, first).empty(), "prefix identity");

    struct Cue : work::ClipPrefix<Source, 4> { using ClipPrefix::ClipPrefix; };
    using Cache = ps2::audio::ReplayCache<work::MonoClip, 2>;
    using Job = work::MonoLoad<Cue, Cache::Candidate, decode, 256>;
    Cache cache(256);
    cache.reset(2);
    work::ReplaceableLoader<Job, 2, 2, true> jobs;
    jobs.start();
    auto cue = [&](Source file) {
        auto value = std::make_shared<Cue>(jobs.mutex, jobs.changed);
        value->source = file;
        value->primed = true;
        return value;
    };
    auto submit = [&](int slot, const auto &member) {
        auto job = std::make_shared<Job>(jobs.mutex, jobs.changed, member, cache.candidate(0));
        jobs.set(slot, job);
        return job;
    };
    auto member = cue(first);
    auto a = submit(0, member), b = submit(1, member);
    a->ready.wait(false); b->ready.wait(false);
    require(a->clip && a->clip == b->clip && decodes == 1, "duplicate full-prefix decode");
    auto partial = submit(0, cue(second));
    partial->ready.wait(false);
    require(partial->clip && partial->clip->pcm.back() == 9, "lost partial prefix suffix");
    cache.remember(0, partial->clip);
    auto hit = submit(0, cue(second));
    hit->ready.wait(false);
    require(hit->clip == partial->clip && decodes == 2, "encoded replay mismatch");
    raw.back() = 10;
    auto miss = submit(0, cue(second));
    miss->ready.wait(false);
    require(miss->clip && miss->clip->pcm.back() == 10 && decodes == 3, "changed suffix reused");
}
} // namespace

int main() {
    try {
        optical();
        components();
#if defined(_WIN32) || defined(__linux__)
        catalog();
#endif
        split_files();
        audio();
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
