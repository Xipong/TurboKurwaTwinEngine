// A standalone checkpoint for both SPU2 cores. Construct the wire image
// independently of the writer so a matching reader/writer error is visible.
#include "iop/spu2_state.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace ps2::iop::spu2;
using Bytes = std::vector<std::uint8_t>;

void check(bool valid, const char *reason) {
    if (!valid) throw std::runtime_error(reason);
}

constexpr std::size_t ram_bytes = (1u << 20) * 2;
constexpr std::size_t voice_bytes = 196;
constexpr std::size_t voices_bytes = 24 * voice_bytes;
// Per-core tail: device commands and registers, four stereo volumes,
// IRQ, ring cursors, transfer count, transfer records and 512 registers.
constexpr std::size_t tail_bytes = 20 + 16 + 1 + 8 + 4 + 512 * 2;
constexpr std::size_t core0 = ram_bytes + 16;  // wet history follows RAM
constexpr std::size_t core1 = core0 + voices_bytes + tail_bytes;
constexpr std::size_t voice = core1 + 22 * voice_bytes;
constexpr std::size_t tail = core1 + voices_bytes;
constexpr std::size_t transfer = tail + 49;

template<class T>
void put(Bytes &bytes, std::size_t at, T value) {
    std::memcpy(bytes.data() + at, &value, sizeof value);
}

Bytes section() {
    Bytes data(core1 + voices_bytes + tail_bytes + 2 * 12);
    put(data, ram_bytes + 12, std::int32_t{-60000});
    put(data, core0 + voices_bytes, 1u << 22);  // KON pending, voice still off

    // The active decoded block is in slot 1. DMA has since rewritten both
    // ADPCM headers, so their end flags disagree with the decoder latches.
    put(data, 17 * 2, std::uint16_t{0x100});
    put(data, voice + 38, 81u);
    put(data, voice + 42, 17u);
    put(data, voice + 48, std::uint32_t{kSustain});
    put(data, voice + 60 + 27 * 2, std::int16_t{801});
    put(data, voice + 60 + 28 * 2, std::int16_t{-200});
    put(data, voice + 176, std::int32_t{133});
    put(data, voice + 180, 7u);
    put(data, voice + 186, std::int16_t{777});
    put(data, voice + 188, std::int16_t{-321});
    data[voice + 190] = 1;
    put(data, voice + 192, 1u);

    // Input samples are carried once, in the planar sound RAM banks.
    // The next two stereo frames straddle the ring boundary.
    put(data, (0x2400 + 511) * 2, std::uint16_t{11});
    put(data, (0x2600 + 511) * 2, std::uint16_t{12});
    put(data, 0x2400 * 2, std::uint16_t{21});
    put(data, 0x2600 * 2, std::uint16_t{22});
    put(data, tail + 16, 5u);
    data[tail + 36] = 1;
    put(data, tail + 37, 511u);
    put(data, tail + 41, 2u);
    put(data, tail + 45, 2u);
    put(data, transfer, 0x1200u);
    put(data, transfer + 4, 256u);
    put(data, transfer + 8, 7);
    put(data, transfer + 12, 0x2000u);
    put(data, transfer + 16, 512u);
    put(data, transfer + 20, 7);
    put(data, data.size() - 2, std::uint16_t{0x1234});
    return data;
}

struct Device {
    std::vector<std::uint16_t> bank = std::vector<std::uint16_t>(kRamWords);
    Core cores[2]{};
    std::int32_t wet[2][2]{};

    void restore(const Bytes &data) {
        ps2::state::Reader s(data.data(), data.size());
        transfer_cores(s, bank, cores, wet);
        s.require_end();
    }

    Bytes save() {
        ps2::state::Writer s;
        transfer_cores(s, bank, cores, wet);
        return std::move(s.out);
    }

    void reject(const Bytes &data) {
        try { restore(data); }
        catch (const std::runtime_error &) { return; }
        throw std::runtime_error("accepted corrupted SPU section");
    }
};

// Compare the actual batch certificate with a closed-form ring-address
// oracle, including both endpoints of each tap's no-wrap interval.
void reverb_tap_windows() {
    ReverbAddressing ring{};
    ring.start = 1403;
    ring.size = 1777; // deliberately not a power of two or multiple of kBatch
    for (unsigned i = 0; i < ring.address.size(); ++i)
        ring.address[i] = (13 + 991 * i) % ring.size;
    ring.delayed = {0, 1, ring.size - 1, 736};
    ReverbAddressing linear;
    unsigned accepted = 0;
    for (unsigned phase = 0; phase < ring.size; ++phase) {
        const auto fits = [&](unsigned tap) {
            const auto p = (phase + tap) % ring.size;
            return p != 0 && p + kBatch / 2 - 1 < ring.size;
        };
        const bool ok = ring.linear_batch(phase, linear);
        check(ok == (std::ranges::all_of(ring.address, fits) && std::ranges::all_of(ring.delayed, fits)),
              "wrong reverb seam");
        if (!ok) continue;
        ++accepted;
        check(linear.start == ring.start && linear.size == ring.size, "changed work area");
        const auto check_bank = [&](const auto &original, const auto &shifted) {
            for (unsigned i = 0; i < original.size(); ++i)
                for (unsigned t = 0; t < kBatch / 2; ++t)
                    for (unsigned back = 0; back <= 1; ++back)
                        check(shifted[i] + t - back == (phase + t + original[i] + ring.size - back) % ring.size,
                              "reverb tap physical address");
        };
        check_bank(ring.address, linear.address);
        check_bank(ring.delayed, linear.delayed);
    }
    check(accepted > ring.size / 2 && accepted < ring.size, "exercise both reverb paths");
}
}

int main() {
    reverb_tap_windows();
    Device d;
    auto &k = d.cores[1];
    k.active_voices = k.pending_keys = 1;
    k.reverb_addressing.emplace();
    auto data = section();
    d.restore(data);
    check(d.cores[0].pending_keys == 1u << 22 && !k.pending_keys, "pending KON");
    check(k.active_voices == 1u << 22 && !k.reverb_addressing, "derived state");
    const auto &v = k.voices[22];
    check(v.current == 1 && v.block[0] == 81 && v.block[1] == 17, "playback slot");
    check(v.block_end[0] && !v.block_end[1] && d.bank[17] == 0x100 && !d.bank[81], "latched ADPCM end flags");
    check(v.position == 7 && v.predictor.older == 133 && v.buffer[1][0] == -200 && v.buffer[0][27] == 801,
          "voice decoder and samples");
    check(v.history[1] == 777 && v.history[2] == -321, "previous ADPCM block");
    check(k.statx_settling == 5 && d.wet[1][1] == -60000 && k.irq, "wet history, STATX and IRQ");
    check(k.input_read == kInputFrames - 1 && k.input_count == 2, "input queue");
    const auto left = kInputBase[1], right = left + kInputFrames;
    check(d.bank[left + k.input_read] == 11 && d.bank[right + k.input_read] == 12 &&
          d.bank[left] == 21 && d.bank[right] == 22, "wrapped planar input");
    check(k.transfers.size() == 2 && k.transfers[0].channel == 7 && k.transfers[0].madr == 0x1200 &&
          k.transfers[1].madr == 0x2000 && k.transfers[1].bytes == 512, "ADMA queue");
    check(k.regs[511] == 0x1234, "register bank");
    check(d.save() == data, "stable checkpoint");

    // A checkpoint is allowed to hold an int32 predictor. The first PCM16
    // output establishes the invariant, not an int16 cast of the input.
    // Include shift 3: its residual can still saturate after that first step.
    constexpr auto lo = std::numeric_limits<std::int32_t>::min();
    constexpr auto hi = std::numeric_limits<std::int32_t>::max();
    for (auto seed : {lo, hi, -32769, -32768, 0, 32767, 32768}) {
        put(data, voice + 172, seed);
        d.restore(data);
        for (unsigned shift = 0; shift < 16; ++shift) {
            ps2::audio::native_adpcm::Block block{
                static_cast<std::uint16_t>(0x310 | shift),
                0x8888, 0x7777, 0xfedc, 0xba98, 0x7654, 0x3210, 0x7878};
            auto h = k.voices[22].predictor;
            ps2::audio::native_adpcm::Samples actual;
            ps2::audio::native_adpcm::decode(block, h, actual);
            std::int64_t x = seed;
            for (unsigned i = 0; i < actual.size(); ++i) {
                int n = (block[1 + i/4] >> (4*(i%4))) & 15;
                if (n >= 8) n -= 16;
                x = std::clamp<std::int64_t>(((x*60 + 32) >> 6) + ((n*4096) >> shift), -32768, 32767);
                check(actual[i] == x, "ADPCM predictor after checkpoint");
            }
            check(h.recent == actual[27] && h.older == actual[26], "ADPCM continuation");
        }
    }

    const auto reject_byte = [&](std::size_t at, std::uint8_t value) {
        const auto saved = std::exchange(data.at(at), value);
        d.reject(data);
        data[at] = saved;
    };
    reject_byte(voice + 190, 2);  // malformed end flag
    reject_byte(voice + 192, 2);  // invalid active slot
    reject_byte(voice + 182, 2);  // playback position past the block
    reject_byte(tail + 38, 2);    // read cursor past the ring
    reject_byte(tail + 42, 2);    // too many queued frames
    data.pop_back();
    d.reject(data);
}
