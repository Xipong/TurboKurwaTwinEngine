#include "ps2/native_lossless_music.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace ps2::iop::native_music;
namespace fs = std::filesystem;
namespace {
struct Workspace {
    fs::path path;
    Workspace() {
        const auto prefix = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned i = 0; i < 128; ++i) {
            path = fs::temp_directory_path() / ("tkte-catalog-" + std::to_string(prefix) + "-" + std::to_string(i));
            if (fs::create_directory(path)) return;
        }
        throw std::runtime_error("cannot allocate unique catalog fixture");
    }
    ~Workspace() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};
void write(const fs::path &path, std::span<const unsigned char> bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    assert(out.good());
}
void wav(const fs::path &path, unsigned bits, std::span<const int> stereo) {
    std::vector<unsigned char> bytes;
    const auto text = [&](std::string_view s) { bytes.insert(bytes.end(), s.begin(), s.end()); };
    const auto le = [&](unsigned value, unsigned width) {
        for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<unsigned char>(value >> (8*i)));
    };
    const unsigned payload = static_cast<unsigned>(stereo.size()) * bits / 8;
    text("RIFF"); le(36 + payload, 4); text("WAVEfmt "); le(16, 4);
    le(1, 2); le(2, 2); le(48000, 4); le(48000 * bits / 4, 4);
    le(bits / 4, 2); le(bits, 2); text("data"); le(payload, 4);
    for (const int sample : stereo) le(static_cast<unsigned>(sample), bits / 8);
    write(path, bytes);
}
}
int main() {
    Workspace work;
    wav(work.path / "cue.wav", 16, std::array{100,-101,200,-201,300,-301,400,-401,500,-501,600,-601});
    wav(work.path / "24.wav", 24, std::array{384,-384,128,-128,8388607,-8388608});
    const std::string hex = "664c61438000002200c000c00000000000000bb802f0000000c000000000000000000000000000000000fff8101800d7000000000000c2a4";
    std::vector<unsigned char> flac;
    for (std::size_t i = 0; i < hex.size(); i += 2)
        flac.push_back(static_cast<unsigned char>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    write(work.path / "silence.flac", flac);

    auto manifest = work.path / "pack.txt";
    const auto pack = [&](std::string_view header) {
        std::ofstream out(manifest);
        out << header << "\n1 9 \"cue.wav\" 1 4 1 5\n2 1 \"24.wav\" - - - -\n3 2 \"silence.flac\" - - - -\n";
    };
    LosslessMusicCatalog catalog;
    const std::string_view format = "FIXTURE_NATIVE_MUSIC";
    pack(format);
    std::string error;
    assert(catalog.load_manifest(manifest, format, &error) && error.empty());
    assert(catalog.tracks().size() == 3 && !catalog.active_reader_count());
    const TrackKey cue{1,9};
    const auto info = catalog.describe(cue);
    assert(info && info->sample_rate == 48000 && info->frame_count == 4 && info->loop &&
           info->loop->begin == 1 && info->loop->end == 4);
    std::array<std::int16_t, 16> pcm{};
    assert(catalog.read_interleaved(cue, 0, pcm));
    assert((pcm == std::array<std::int16_t,16>{200,-201,300,-301,400,-401,500,-501,300,-301,400,-401,500,-501,300,-301}));
    std::array<std::int16_t, 3> left{}, right{};
    const auto offset = std::numeric_limits<std::uint64_t>::max();
    assert(catalog.replace(cue, offset, left, right));
    for (unsigned i = 0; i < left.size(); ++i) {
        const auto source = 3 + static_cast<int>(((offset-1)%3+i)%3);
        assert(left[i] == 100 * source && right[i] == -100 * source - 1);
    }
    assert(catalog.read_interleaved({2,1}, 0, std::span(pcm).first(6)));
    assert(std::equal(pcm.begin(), pcm.begin()+6, std::array<std::int16_t,6>{2,-2,0,0,32767,-32768}.begin()));
    const auto before_left = left, before_right = right;
    assert(!catalog.replace({2,1}, 1, left, right));
    assert(left == before_left && right == before_right);
    std::uint64_t checked = 0;
    assert(catalog.verify_pcm({3,2}, &checked) && checked == 192);
    assert(catalog.read_interleaved({3,2}, 184, pcm));
    assert(std::all_of(pcm.begin(), pcm.end(), [](auto value) { return value == 0; }));

    // Invalid adapter admission never replaces the previous immutable catalog.
    pack("OTHER_FORMAT");
    assert(!catalog.load_manifest(manifest, format, &error));
    assert(!error.empty() && catalog.describe(cue));
    assert(catalog.read_interleaved(cue, 0, pcm));
    assert(pcm[0] == 200);
}
