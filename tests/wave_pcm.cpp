#include "ps2/wave_pcm.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace {
using namespace ps2::audio::wave;

// A padded odd JUNK chunk, extensible integer FL/FR, four 24-bit frames.
constexpr std::array<unsigned char, 102> wave{
    'R','I','F','F', 94,0,0,0, 'W','A','V','E',
    'J','U','N','K', 1,0,0,0, 0x77,0,
    'f','m','t',' ', 40,0,0,0, 0xfe,0xff, 2,0, 0x80,0xbb,0,0,
    0,0x65,4,0, 6,0, 24,0, 22,0, 24,0, 3,0,0,0,
    1,0,0,0,0,0,16,0,128,0,0,170,0,56,155,113,
    'd','a','t','a', 24,0,0,0,
    0,0,128, 255,255,127, 128,254,255, 128,1,0,
    128,255,255, 128,0,0, 127,255,255, 129,0,0
};

// Data may precede fmt. The rate is a caller policy, not a RIFF rule.
constexpr std::array<unsigned char, 48> plain{
    'R','I','F','F', 40,0,0,0, 'W','A','V','E',
    'd','a','t','a', 4,0,0,0, 0,128,255,127,
    'f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0x44,0xac,0,0,
    0x10,0xb1,2,0, 4,0, 16,0
};

auto inspect(std::span<const unsigned char> bytes, std::size_t readable) {
    return parse_stereo_pcm(bytes.first<12>(), bytes.size(), [&](std::uint64_t at, unsigned char *out, std::size_t n) {
        if (at > readable || n > readable-at) return false;
        std::copy_n(bytes.data()+at, n, out);
        return true;
    });
}
} // namespace

int main() {
    // Header inspection never reads the payload. Conversion rounds ties to even.
    const auto format = inspect(wave, 78);
    if (!format || format->sample_rate != 48000 || format->data_offset != 78 ||
        format->frames != 4 || format->bits != 24) return 1;
    std::array<std::int16_t, 8> out{};
    if (!decode_stereo(format->bits, std::span(wave).subspan(format->data_offset), out) ||
        out != std::array<std::int16_t, 8>{-32768,32767,-2,2,0,0,-1,1}) return 2;
    const auto saved = out;
    if (decode_stereo(24, std::span(wave).last(23), out) ||
        decode_stereo(16, std::span(wave).last(14), std::span(out).first(7)) ||
        decode_stereo(32, std::span(wave).last(32), out) || out != saved) return 3;
    const auto other = inspect(plain, plain.size());
    if (!other || other->sample_rate != 44100 || other->data_offset != 20 ||
        other->frames != 1 || other->bits != 16) return 4;
    std::array<std::int16_t, 2> pair{};
    if (!decode_stereo(16, std::span(plain).subspan(20,4), pair) ||
        pair != std::array<std::int16_t, 2>{-32768,32767}) return 5;
    if (inspect(wave, 77) || inspect(std::span(wave).first(101), 101)) return 6;
    // Invalid size, channel geometry, byte rate, alignment, cbSize, precision,
    // speaker mask, PCM GUID, and payload length must all reject registration.
    for (unsigned index : {4, 26, 32, 38, 42, 44, 46, 48, 50, 54, 69, 74}) {
        auto bad = wave;
        bad[index] ^= 1;
        if (inspect(bad, bad.size())) return 10 + index;
    }
    auto bad = wave;
    bad[54] = 3; // float GUID
    if (inspect(bad, bad.size())) return 90;
    bad = wave;
    bad[74] = 23; // padded extent still fits, but not a whole stereo frame
    if (inspect(bad, bad.size())) return 91;
    bad = wave;
    std::copy_n(bad.begin()+70, 4, bad.begin()+12); // duplicate data chunk
    if (inspect(bad, bad.size())) return 92;
}
