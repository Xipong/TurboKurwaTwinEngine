#pragma once

#include "native_adpcm.hpp"
#include "voice_dsp.hpp"
#include "ps2/state_stream.hpp"

#include <array>
#include <deque>
#include <optional>

namespace ps2::iop::spu2 {

constexpr std::uint32_t kRamWords = 1u << 20;
constexpr std::uint32_t kRamMask = kRamWords - 1;
constexpr std::uint64_t kCyclesPerSample = 768;
constexpr unsigned kBatch = 32;
constexpr unsigned kInputFrames = 512;
constexpr std::uint32_t kInputBase[2] = {0x2000u, 0x2400u};
constexpr unsigned kSpuLine = 9;
static_assert(kInputFrames % kBatch == 0);

constexpr unsigned input_batch(std::uint64_t tick) {
    return static_cast<unsigned>(tick / (kBatch * kCyclesPerSample) % (kInputFrames / kBatch) * kBatch);
}

using audio::voice_dsp::Envelope;
using audio::voice_dsp::Phase;
using enum audio::voice_dsp::Phase;

struct Voice {
    std::uint16_t voll = 0, volr = 0, pitch = 0, adsr1 = 0, adsr2 = 0;
    Envelope vol[2];
    std::uint32_t ssa = 0, lsax = 0, next = 0, block[2] = {};
    bool lsax_written = false, end = false;
    Phase phase = kOff;
    Envelope env;
    audio::native_adpcm::Samples buffer[2]{};
    audio::native_adpcm::History predictor{};
    std::uint32_t position = 0;
    std::int16_t history[3]{};
    bool block_end[2]{};
    unsigned current{};

    void validate() const {
        if (current > 1 || position >= audio::native_adpcm::block_samples * 4096)
            throw std::runtime_error("invalid SPU2 voice position");
        if (static_cast<unsigned>(phase) > kRelease)
            throw std::runtime_error("invalid SPU2 voice phase");
    }

    void state(ps2::state::Stream &s) {
        s.fields(voll, volr, pitch, adsr1, adsr2, vol, ssa, lsax, next, block);
        s.fields(lsax_written, end, phase, env, buffer, predictor, position, history);
        // DMA may already have overwritten the headers of both decoded blocks.
        s.fields(block_end[0], block_end[1], current);
        validate();
    }
};

struct Transfer {
    std::uint32_t madr = 0, bytes = 0;
    int channel = -1;
};

struct ReverbAddressing {
    std::uint32_t start{}, size{};
    std::array<std::uint32_t, 22> address{};
    std::array<std::uint32_t, 4> delayed{};

    // Rebase one batch of the periodic tap bank. Every access from a rebased
    // p is p+t, or p+t-1 for a reflection predecessor. Both are linear in t
    // throughout the batch iff 1 <= p <= size-steps (conservative for taps
    // without predecessors). Otherwise keep the normal circular addressing.
    bool linear_batch(std::uint32_t phase, ReverbAddressing &out) const {
        constexpr unsigned steps = kBatch / 2;
        // Don't speculate on small rooms: each tap disqualifies at most
        // 'steps' phases, so this bound guarantees at least half the phases fit.
        if (size < 2 * steps * (address.size() + delayed.size())) return false;
        out.start = start;
        out.size = size;
        const auto limit = size - steps;
        const auto translate = [&](const auto &from, auto &to) {
            bool valid = true;
            for (unsigned i = 0; i < from.size(); ++i) {
                const auto sum = phase + from[i];
                const auto p = sum < size ? sum : sum - size;
                to[i] = p;
                valid &= p - 1 < limit;
            }
            return valid;
        };
        return translate(address, out.address) && translate(delayed, out.delayed);
    }
};

struct Core {
    Voice voices[24];
    std::uint32_t pending_keys = 0;    // restored device commands, consumed at the next tick
    std::uint32_t active_voices = 0;  // derived from KON and envelope state
    std::uint16_t attr = 0, admas = 0;
    std::uint32_t irqa = 0x800u, tsa = 0;
    std::uint16_t mvol[2] = {0x3FFF, 0x3FFF}, bvol[2] = {0x7FFF, 0x7FFF}, avol[2] = {0x7FFF, 0x7FFF}, evol[2] = {};
    bool irq = false;
    unsigned input_read = 0, input_count = 0;
    std::deque<Transfer> transfers;
    std::uint16_t regs[0x200] = {};
    std::optional<ReverbAddressing> reverb_addressing;
    // reads of STATX that still say "not ready" after the core was just enabled
    std::uint32_t statx_settling = 0;
};

// The physical RAM planes are also the playback queue. Save only their cursors.
inline void transfer_cores(ps2::state::Stream &s, std::vector<std::uint16_t> &ram,
                           Core (&cores)[2], std::int32_t (&history)[2][2]) {
    s.bytes(ram.data(), kRamWords * sizeof(std::uint16_t));
    s.pod(history);
    for (Core &k : cores) {
        for (auto &voice : k.voices) voice.state(s);
        s.fields(k.pending_keys, k.attr, k.admas, k.irqa, k.tsa, k.statx_settling);
        if (k.pending_keys >> std::size(k.voices))
            throw std::runtime_error("invalid SPU2 key mask");
        if (s.loading()) {
            k.active_voices = 0;
            for (unsigned index = 0; index < std::size(k.voices); ++index)
                if (k.voices[index].phase != kOff) k.active_voices |= 1u << index;
            k.reverb_addressing.reset();
        }
        s.fields(k.mvol, k.bvol, k.avol, k.evol, k.irq);
        s.fields(k.input_read, k.input_count);
        if (k.input_read >= kInputFrames || k.input_count > kInputFrames)
            throw std::runtime_error("invalid SPU2 input queue");
        s.deque(k.transfers, [&s](Transfer &t) {
            s.fields(t.madr, t.bytes, t.channel);
        });
        s.pod(k.regs);
    }
}
} // namespace ps2::iop::spu2
