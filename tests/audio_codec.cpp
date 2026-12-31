#include "ps2/audio_codec.hpp"
#include "ps2/audio_mix.hpp"

#include <array>
#include <cstdint>
#include <span>

int main() {
    using namespace ps2::audio::adx;
    const auto coef = coefficients(48000, 500);
    if (coef.newest != 7400 || coef.older != -3342) return 1;
    if (prediction(0x40000000, 0x40000000) != -524288 || prediction(0, 0xffffffff) != -1 ||
        sample_sum(1, 0xffffffff, 2) != -1 || sample_sum(1, 0x7fffffff, 2) != -1) return 2;

    // Upper scale bits reserved, high nibble first, floor negative predictions.
    std::array<std::uint8_t, 18> mono{0x60, 1, 0x78, 0xf1};
    History history{3, 5};
    std::array<std::int16_t, 32> pcm{};
    if (!decode_block(mono, ScaleMask::low13, {4096, -2048}, history, pcm) ||
        pcm[0] != 14 || pcm[1] != -4 || pcm[2] != -13 || pcm[3] != -9) return 3;
    mono = {0x1f, 0xff, 0x78, 0x71};
    history = {};
    if (!decode_block(mono, ScaleMask::low13, {4096, 0}, history, pcm) ||
        pcm[0] != 32767 || pcm[1] != -32768 || pcm[2] != 24576 || pcm[3] != 32767 ||
        history != History{32767, 32767}) return 4;
    const auto saved = pcm;
    mono[0] |= 0x80;
    if (decode_block(mono, ScaleMask::low13, coef, history, pcm) || pcm != saved ||
        history != History{32767, 32767}) return 5;

    std::array<std::uint8_t, 36> block{0x20, 0, 0x1f};
    block[19] = 2;
    block[20] = 0x8f;
    std::array<History, 2> stereo{};
    std::array<std::int16_t, 64> interleaved{};
    if (!decode_stereo_block<true>(block, ScaleMask::low15, {}, stereo, interleaved) ||
        interleaved[0] != 8193 || interleaved[1] != -24 || interleaved[2] != -8193 || interleaved[3] != -3)
        return 6;

    // Compare every published frame with two independent channel calls,
    // including continuation across blocks and a history-only seek.
    stereo = {History{100, -1}, History{-200, 99}};
    auto preroll = stereo, channels = stereo;
    std::array<std::int16_t, 64> scratch{};
    scratch.fill(42);
    const auto untouched = scratch;
    for (unsigned n = 0; n < 64; ++n) {
        for (unsigned i = 0; i < block.size(); ++i)
            block[i] = static_cast<std::uint8_t>(n * 79 + i * 113 + 17);
        block[0] &= 0x7f;
        block[18] &= 0x7f;
        if (!decode_stereo_block<true>(block, ScaleMask::low15, coef, stereo, interleaved) ||
            !decode_stereo_block<false>(block, ScaleMask::low15, coef, preroll, scratch) ||
            preroll != stereo || scratch != untouched) return 7;
        for (unsigned ch = 0; ch < 2; ++ch) {
            const auto part = std::span(block).subspan(ch * 18).first<18>();
            if (!decode_block(part, ScaleMask::low15, coef, channels[ch], pcm) || channels[ch] != stereo[ch]) return 8;
            for (unsigned i = 0; i < pcm.size(); ++i)
                if (interleaved[2 * i + ch] != pcm[i]) return 9;
        }
    }
    block[18] |= 0x80;
    if (decode_stereo_block<true>(block, ScaleMask::low15, coef, stereo, scratch) ||
        decode_stereo_block<false>(block, ScaleMask::low15, coef, preroll, scratch) ||
        stereo != channels || preroll != channels || scratch != untouched) return 10;

    // Split at every phase, including odd half-rate starts and the final
    // carried sample. A source must add to both bus lanes, not replace them.
    using ps2::audio::mix_mono_linear;
    using ps2::audio::phase_one_q15;
    const std::int16_t source[]{-3, 4, -7, 11};
    const int expected[]{0, -1, -2, 0, 2, -1, -4, 1, 5};
    for (unsigned split = 0; split <= 9; ++split) {
        std::int32_t bus[9][2];
        for (auto &frame : bus) { frame[0] = 4; frame[1] = -9; }
        mix_mono_linear(std::span(bus).first(split), source, 0, phase_one_q15 / 2, 128);
        mix_mono_linear(std::span(bus).subspan(split), source, split, phase_one_q15 / 2, 128);
        for (unsigned i = 0; i < 9; ++i)
            if (bus[i][0] != 4 + expected[i] || bus[i][1] != -9 + expected[i]) return 11;
    }
    std::int32_t bus[6][2]{};
    mix_mono_linear(bus, source, 0, 3 * phase_one_q15 / 4, 256);
    const int fractional[]{0, -3, 0, 1, -7, 6};
    for (unsigned i = 0; i < 6; ++i)
        if (bus[i][0] != fractional[i] || bus[i][1] != fractional[i]) return 12;
}
